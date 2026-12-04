//------------------------------------------------------------------------------
/**
 * Copyright (c) 2026 Shunji Ogawa.
 * SPDX-License-Identifier: MIT
 *
 * @file overlap_review.cpp
 * @brief 二人の同時発話の短い区間だけを分離・再認識する
 * @version 1.2.0
 * @date 2026/12/03
 * @author Shunji Ogawa
 *
 * @par 更新履歴
 * <pre>
 * 1.2.0 Shunji Ogawa 2026/12/03 新規作成
 * 1.2.0 Shunji Ogawa 2026/12/04 ADR1466で録音内の話者番号へ対応し第三者の音声を除外
 * </pre>
 */
//------------------------------------------------------------------------------
#include "inference/overlap_review.h"

#include "inference/local_engines.h"
#include "inference/model_store.h"
#include <onnxruntime_cxx_api.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace koefude {
namespace {

constexpr std::size_t				  K_REVIEW_LIMIT = 8 ; // 一操作で分離する短窓数の上限
constexpr int						  K_MAX_SPEAKERS = 20 ; // 人数指定の上限
constexpr std::int64_t				  K_WINDOW_MS = 4000 ; // 変換済みONNXの固定窓長
constexpr std::int64_t				  K_MIN_OVERLAP_MS = 150 ; // 短い推定境界の重なりだけでは実行しない
constexpr int						  K_SAMPLES_PER_MS = K_SAMPLE_RATE / 1000 ; // 16 kHzからmsへ変換
constexpr std::size_t				  K_SAMPLES = K_WINDOW_MS * K_SAMPLES_PER_MS ; // 4秒のfloat数
constexpr std::size_t				  K_MAX_TRACK_TEXT = 1024 ; // 4秒の比較表示本文のbyte上限
constexpr std::array<std::int64_t, 2> K_INPUT_SHAPE{1, K_SAMPLES} ; // ONNXの入力契約

/** @brief 元録音の分離窓と、窓を選んだ重なりの長さを保持します */
struct Window {
	/// 分離窓の元録音における先頭（ms）
	std::int64_t	   beginMs ;
	/// 元録音にある窓終端（ms）
	std::int64_t	   endMs ;
	/// 優先度に使う推定重なりの長さ（ms）
	std::int64_t	   overlapMs ;
	/// 録音全体での二人の表示番号
	std::array<int, 2> speakers ;
} ;

/** @brief 話者一人の活動を表す元録音の半開区間 */
struct SpeakerRange {
	/// 区間開始（ms）
	std::int64_t startMs ;
	/// 区間終了（ms）
	std::int64_t endMs ;
} ;

using SpeakerRanges = std::vector<std::vector<SpeakerRange>> ; // 初出で決まる表示番号から1を引いた添字

//------------------------------------------------------------------------------
/**
 * @brief 全録音の初出順で話者ごとの活動を索引化する
 * @param[in] turns 通常話者分離で検証済みの元時刻とraw話者ID
 * @param[in] stop 取消しtoken
 * @return 表示番号順の、話者ごとに結合した昇順・非重複区間。上限超過なら空
 */
//------------------------------------------------------------------------------
[[nodiscard]] SpeakerRanges indexSpeakers( const std::span<const SpeakerTurn> turns, const std::stop_token stop)
{
	std::vector<SpeakerTurn> ordered( turns.begin(), turns.end()) ; // 初出順に整列する所有copy
	std::sort( ordered.begin(), ordered.end(),
		//------------------------------------------------------------------------------
		/**
		 * @brief 通常の話者結合と同じ時刻・raw ID順を定める
		 * @param[in] left 左の元話者区間
		 * @param[in] right 右の元話者区間
		 * @return 左の開始時刻が早いか、同時刻でIDが小さいときtrue
		 */
		//------------------------------------------------------------------------------
		[]( const SpeakerTurn &left, const SpeakerTurn &right)
		{
			return left.startMs < right.startMs ||
				   (left.startMs == right.startMs && left.speaker < right.speaker) ;
		}) ;
	SpeakerRanges			   speakers ; // 話者ごとに連続・重複範囲を結合する索引
	std::map<int, std::size_t> indices ; // raw IDから表示番号の添字への対応
	// 初出で添字を確定してから、同じ話者の活動時間を登録する
	for( const auto &turn : ordered) {
		checkCancelled( stop) ;
		const auto [entry, inserted] = indices.try_emplace( turn.speaker, speakers.size()) ; // 初出時だけ末尾へ割り当て
		// 新しい話者は受付可能な人数の範囲に限る
		if( inserted) {
			// 上限を超えた結果から部分的な話者番号を作らない
			if( speakers.size() == static_cast<std::size_t>( K_MAX_SPEAKERS)) {
				return {} ;
			}
			speakers.emplace_back() ;
		}
		auto &ranges = speakers[entry->second] ; // 今の話者の活動範囲
		// 接するか重複する活動時間は同じ話者の連続とする
		if( !ranges.empty() && ranges.back().endMs >= turn.startMs) {
			ranges.back().endMs = std::max( ranges.back().endMs, turn.endMs) ;
		} else {
			ranges.push_back( {turn.startMs, turn.endMs}) ;
		}
	}
	return speakers ;
}

//------------------------------------------------------------------------------
/**
 * @brief 三人目以降が話す時刻を、対象二人の分離窓から除く
 * @param[in,out] window 除外前の窓。成功時は実音声の範囲に切り詰め、失敗時は呼出し元が破棄する
 * @param[in] overlapStart 窓内で対象二人が重なる先頭（ms）
 * @param[in] overlapEnd 窓内で対象二人が重なる終端（ms）
 * @param[in] speakers 通常の話者番号順の活動区間索引
 * @return 対象二人の重なりに他の話者が入らず、分離可能な場合はtrue
 */
//------------------------------------------------------------------------------
[[nodiscard]] bool clipContext( Window &window, const std::int64_t overlapStart, const std::int64_t overlapEnd,
							   const SpeakerRanges &speakers)
{
	// 対象の二人を除き、残る全話者について重なりの前後の活動を調べる
	for( std::size_t index = 0; index < speakers.size(); ++index) {
		const auto speaker = static_cast<int>( index + 1) ; // 録音全体の表示番号
		// 対象二人の単独発話は分離と話者照合のために残す
		if( speaker == window.speakers[0] || speaker == window.speakers[1]) {
			continue ;
		}
		const auto &ranges = speakers[index] ; // 時刻順に結合済みの活動区間
		const auto	next = std::upper_bound( ranges.begin(), ranges.end(), overlapStart,
			//------------------------------------------------------------------------------
			/**
			 * @brief 対象の始点より後に終了する活動区間を探す
			 * @param[in] start 二人が重なる開始（ms）
			 * @param[in] range 第三者の活動区間
			 * @return 活動が対象の開始より後まで続く場合はtrue
			 */
			//------------------------------------------------------------------------------
			[]( const std::int64_t start, const SpeakerRange &range)
			{
				return start < range.endMs ;
			}) ;
		// 対象の重なりに第三者が入る場合は、音声を二人に割り当てない
		if( next != ranges.end() && next->startMs < overlapEnd) {
			return false ;
		}
		// 対象より前と後の発話は、その直後・直前で文脈を切る
		if( next != ranges.begin()) {
			window.beginMs = std::max( window.beginMs, std::prev( next)->endMs) ;
		}
		if( next != ranges.end()) {
			window.endMs = std::min( window.endMs, next->startMs) ;
		}
	}
	return true ;
}

//------------------------------------------------------------------------------
/**
 * @brief 二人が同時に有効な時間範囲から、長い候補を優先して有界窓を選ぶ
 * @param[in] lines 時刻順の通常話者付き行。本文は選定に使わない
 * @param[in] speakers 通常の話者番号順の活動区間索引
 * @param[in] duration 録音の正規化PCM長（ms）
 * @param[in] stop 取消しtoken
 * @return 元時刻順で互いに重複しない最大8窓
 */
//------------------------------------------------------------------------------
[[nodiscard]] std::vector<Window> selectWindows( const std::span<const TranscriptLine> lines,
												const SpeakerRanges &speakers, const std::int64_t duration,
												const std::stop_token stop)
{
	std::vector<Window> candidates ; // 同時発話の有効範囲から生成する候補
	const auto			lastBegin = std::max<std::int64_t>( 0, duration - K_WINDOW_MS) ; // 末尾に寄せる最大位置
	// 通常の話者結合が根拠を持つ重なりだけを候補にする
	for( const auto &line : lines) {
		checkCancelled( stop) ;
		// 単独発話や順番に会話している区間を分離しない
		if( line.attribution.kind != AttributionKind::ESTIMATED_OVERLAP) {
			continue ;
		}
		// 同じ行の複数候補のうち、実時間で二人が重なる区間だけを選ぶ
		for( const auto &span : line.attribution.spans) {
			const auto durationMs = span.endMs - span.startMs ; // 同時に有効な推定時間
			// 二人の表示番号と分離対象になる時間を確定できる範囲に限る
			if( span.speakers.size() != 2 || durationMs < K_MIN_OVERLAP_MS || span.speakers.front() <= 0 ||
			   span.speakers.back() > static_cast<int>( speakers.size())) {
				continue ;
			}
			const auto begin = std::clamp( span.startMs + durationMs / 2 - K_WINDOW_MS / 2, std::int64_t{}, lastBegin) ;
			const auto end = std::min( duration, begin + K_WINDOW_MS) ; // 録音内の末尾
			const auto overlapStart = std::max( span.startMs, begin) ; // 窓内で二人が重なる先頭
			const auto overlapEnd = std::min( span.endMs, end) ; // 窓内で二人が重なる末尾
			Window	   window{begin,
						  end,
						  overlapEnd - overlapStart,
							  {span.speakers[0], span.speakers[1]}} ; // 第三者の前後で切り詰め可能な候補
			// 元話者区間で第三者を検出できた部分は扱わない
			if( clipContext( window, overlapStart, overlapEnd, speakers)) {
				candidates.push_back( window) ;
			}
		}
	}
	//------------------------------------------------------------------------------
	/**
	 * @brief 窓候補を選ぶ優先順を固定する
	 * @param[in] left 左候補
	 * @param[in] right 右候補
	 * @return 重なりが長く、同じ長さでは元時刻が早ければtrue
	 */
	//------------------------------------------------------------------------------
	const auto priority = []( const Window &left, const Window &right)
	{
		return left.overlapMs > right.overlapMs || (left.overlapMs == right.overlapMs && left.beginMs < right.beginMs) ;
	} ;
	std::sort( candidates.begin(), candidates.end(), priority) ;
	std::vector<Window> selected ; // 元録音で重複なく表示する候補
	// 残りを処理しても8窓を超えず、同じ音声範囲を二重に表示しない
	for( const auto &candidate : candidates) {
		// 設定した範囲に達したため残りの候補を見送る
		if( selected.size() == K_REVIEW_LIMIT) {
			break ;
		}
		const auto position = std::lower_bound( selected.begin(), selected.end(), candidate.beginMs,
			//------------------------------------------------------------------------------
			/**
			 * @brief 既存窓と挿入候補の先頭時刻を照合する
			 * @param[in] existing 選択済み窓
			 * @param[in] begin 挿入候補の先頭位置（ms）
			 * @return 選択済み窓が候補より早ければtrue
			 */
			//------------------------------------------------------------------------------
			[]( const Window &existing, const std::int64_t begin)
			{
				return existing.beginMs < begin ;
			}) ;
		// 前後の選択済み窓と交差しない場合だけ、元時刻順の位置へ挿入する
		if( (position == selected.begin() || (position - 1)->endMs <= candidate.beginMs) &&
		   (position == selected.end() || candidate.endMs <= position->beginMs)) {
			selected.insert( position, candidate) ;
		}
	}
	return selected ;
}

//------------------------------------------------------------------------------
/**
 * @brief 同じ窓内の単独話者の波形を照合し、二波形の表示話者を定める
 * @param[in] window 元録音上の対象窓
 * @param[in] speakers 通常の話者番号順の活動区間索引
 * @param[in] mixed 分離器に渡した4秒の元PCM
 * @param[in] separated 同じ時刻軸の波形A、Bを順に連ねたCPU buffer
 * @return 出力A、Bに対応する表示番号。根拠不足では両方0
 */
//------------------------------------------------------------------------------
[[nodiscard]] std::array<int, 2> identifyTracks( const Window &window, const SpeakerRanges &speakers,
												const std::span<const float> mixed,
												const std::span<const float> separated)
{
	std::array<std::array<int, K_WINDOW_MS + 1>, 2> edges{} ; // 話者別の区間差分
	// 対象二人だけの活動端点から窓内の単独発話を判定する
	for( std::size_t speaker = 0; speaker < window.speakers.size(); ++speaker) {
		const auto &ranges = speakers[static_cast<std::size_t>( window.speakers[speaker] - 1)] ; // 元録音の活動区間
		// 各話者の時間順の範囲を窓へ切り詰めて適用する
		for( const auto &range : ranges) {
			const auto begin = std::max( range.startMs, window.beginMs) ; // 窓に切り詰めた開始
			const auto end = std::min( range.endMs, window.endMs) ; // 窓に切り詰めた終了
			// 窓内に正の長さがある区間だけを活動に数える
			if( begin < end) {
				++edges[speaker][begin - window.beginMs] ;
				--edges[speaker][end - window.beginMs] ;
			}
		}
	}
	std::array<int, 2>					 active{} ; // 時刻ごとの二人の区間数
	std::array<int, 2>					 soloMs{} ; // 各話者が単独で活動した長さ
	std::array<double, 2>				 sourceEnergy{} ; // 各話者の単独発話の元波形の二乗和
	std::array<std::array<double, 2>, 2> dots{} ; // 単独の元波形と各出力との内積
	std::array<std::array<double, 2>, 2> energy{} ; // 照合範囲内の各出力の二乗和
	// 実際に録音のある窓の先頭から末尾まで単独発話だけを累積する
	for( std::int64_t ms = 0; ms < window.endMs - window.beginMs; ++ms) {
		active[0] += edges[0][ms] ;
		active[1] += edges[1][ms] ;
		// 両方が同時に活動または両方なしの場合は照合に使わない
		if( (active[0] == 0) == (active[1] == 0)) {
			continue ;
		}
		const auto speaker = active[0] > 0 ? 0 : 1 ; // このmsの単独話者
		++soloMs[speaker] ;
		// 1msを構成する全sampleを同じ時刻の分離波形と照合する
		for( int offset = 0; offset < K_SAMPLES_PER_MS; ++offset) {
			const auto	 index = static_cast<std::size_t>( ms * K_SAMPLES_PER_MS + offset) ;
			const double input = mixed[index] ; // 16kHzの元単独音声
			sourceEnergy[speaker] += input * input ;
			// 単独発話が、2波形それぞれにどれだけ残るか調べる
			for( std::size_t track = 0; track < 2; ++track) {
				const double value = separated[track * K_SAMPLES + index] ; // 同時刻の分離後sample
				dots[speaker][track] += input * value ;
				energy[speaker][track] += value * value ;
			}
		}
	}
	std::array<int, 2> claimed{} ; // 対象の各話者が一致した波形番号
	// 両方の話者それぞれに単独時間、相関、漏れ込みとの差を要求する
	for( std::size_t speaker = 0; speaker < 2; ++speaker) {
		const auto	&dot = dots[speaker] ; // 二波形への元波形の内積
		const auto	 strongest = std::abs( dot[0]) >= std::abs( dot[1]) ? 0 : 1 ; // にじみより大きい候補
		const double peak = std::abs( dot[strongest]) ; // 優勢な対応の強度
		// 200ms未満、実質無音、相関0.6未満、他方の2倍未満は判断を見送る
		if( soloMs[speaker] < 200 || sourceEnergy[speaker] < 0.0003 ||
		   peak * peak < 0.36 * sourceEnergy[speaker] * energy[speaker][strongest] ||
		   peak <= 2.0 * std::abs( dot[1 - strongest])) {
			return {} ;
		}
		claimed[speaker] = strongest ;
	}
	// 同じ波形を二人に対応付けない
	if( claimed[0] == claimed[1]) {
		return {} ;
	}
	return claimed[0] == 0 ? window.speakers : std::array{window.speakers[1], window.speakers[0]} ;
}

} // namespace

//------------------------------------------------------------------------------
/**
 * @brief 同時発話の4秒窓を分離し、同じParakeetの確認用再認識を行う
 * @param[in] audio 元16 kHz mono PCM。同期中だけ借用
 * @param[in] options 受付済みASRと試用モデルの領域
 * @param[in] turns 通常話者分離で得た元時刻の区間とraw ID
 * @param[in] lines 通常話者付き本文の同時発話の根拠
 * @param[in] stop 実効取消しtoken
 * @param[in] progress 任意の同期進捗通知
 * @return 通常本文と独立の比較結果
 * @throws OperationError モデル・推論異常または取消し
 */
//------------------------------------------------------------------------------
OverlapReview reviewOverlappingSpeech( const AudioData &audio, const EngineOptions &options,
									  const std::span<const SpeakerTurn>	turns,
									  const std::span<const TranscriptLine> lines, const std::stop_token stop,
									  const ProgressCallback &progress)
{
	OverlapReview review ; // 未認識の候補も通常本文とは別に保持する
	// 試用対象外を現在のモデルの再認識に読み替えない
	if( options.asrModel != AsrModel::PARAKEET || options.asrProfile != AsrProfile::QUALITY ||
	   options.expectedSpeakers < 2 || options.expectedSpeakers > K_MAX_SPEAKERS || !options.diarization ||
	   !options.speechFilter || options.overlapModelRoot.empty()) {
		return review ;
	}
	const auto speakers = indexSpeakers( turns, stop) ; // 通常結果と共通の話者順と活動時間
	const auto candidates = selectWindows( lines, speakers, static_cast<std::int64_t>( audio.sampleCount() / 16), stop) ;
	// 推定重なりがない場合は試験資産やASRモデルを読み込まない
	if( candidates.empty()) {
		return review ;
	}
	reportProgress( progress, Stage::SEPARATING_OVERLAP, -1) ;
	AudioData packed ; // 分離済みの最大16波形を逐次認識用に連ねる
	packed.samples.reserve( candidates.size() * 2 * K_SAMPLES) ;
	std::vector<AsrSampleWindow> windows ; // packed PCM上で別々に認識する範囲
	windows.reserve( candidates.size() * 2) ;
	review.clips.reserve( candidates.size()) ;
	{
		const auto model = verifyModel( options.overlapModelRoot, ModelId::MOSSFORMER2_OVERLAP, stop) ;
		try {
			const Ort::Env		env( ORT_LOGGING_LEVEL_ERROR, "koefude-overlap") ; // 試用専用のCPU session
			Ort::SessionOptions sessionOptions ; // 既存ASRのnative contextと同時に保持しない
			sessionOptions.SetIntraOpNumThreads( 4) ;
			sessionOptions.SetInterOpNumThreads( 1) ;
			Ort::Session	   session( env, model.path.c_str(), sessionOptions) ;
			const auto		   memory = Ort::MemoryInfo::CreateCpu( OrtArenaAllocator, OrtMemTypeDefault) ;
			std::vector<float> mixed( K_SAMPLES) ; // 固定窓。録音末尾以降は0を入れる
			const char		  *inputName = "mix" ; // 固定変換版の契約
			const char		  *outputName = "sources" ;
			// 推定重なりを含む各候補を、一つのCPUモデルで順に分離する
			for( const auto &candidate : candidates) {
				checkCancelled( stop) ;
				const auto count = static_cast<std::size_t>( (candidate.endMs - candidate.beginMs) * K_SAMPLES_PER_MS) ;
				std::fill( mixed.begin(), mixed.end(), 0.0F) ;
				audio.readSamples( static_cast<std::uint64_t>( candidate.beginMs) * K_SAMPLES_PER_MS,
								  std::span( mixed).first( count)) ;
				auto input = Ort::Value::CreateTensor<float>( memory, mixed.data(), mixed.size(), K_INPUT_SHAPE.data(),
															 K_INPUT_SHAPE.size()) ;
				const auto output = session.Run( Ort::RunOptions{nullptr}, &inputName, &input, 1, &outputName, 1) ;
				checkCancelled( stop) ;
				const auto info = output.at( 0).GetTensorTypeAndShapeInfo() ; // 検証してから固定長で値を読む
				// 意図した二つのfloat波形以外を認識へ渡さない
				if( info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
				   info.GetShape() != std::vector<std::int64_t>{2, K_SAMPLES}) {
					throw OperationError( ErrorKind::INFERENCE_FAILED) ;
				}
				const auto values = std::span( output[0].GetTensorData<float>(), 2 * K_SAMPLES) ;
				// 非有限sampleを含む出力が正常な発言として保存されないよう検証する
				for( const auto value : values) {
					if( !std::isfinite( value)) {
						throw OperationError( ErrorKind::INFERENCE_FAILED) ;
					}
				}
				review.clips.push_back(
					{candidate.beginMs, candidate.endMs, {}, identifyTracks( candidate, speakers, mixed, values)}) ;
				// 二人分を独立した認識窓として連結し、元録音位置は別に保持する
				for( std::size_t track = 0; track < 2; ++track) {
					const auto clip = values.subspan( track * K_SAMPLES, count) ;
					float	   peak = 1.0F ; // 出力が1を超える場合にだけピークを下げる
					// 全sampleの共通倍率で波形を正規化する
					for( const auto value : clip) {
						peak = std::max( peak, std::abs( value)) ;
					}
					const auto begin = packed.samples.size() ; // この波形のpacked先頭
					// ひとつの認識窓の有効sampleだけを書き出す
					for( const auto value : clip) {
						packed.samples.push_back( value / peak) ;
					}
					windows.push_back( {begin, packed.samples.size()}) ;
				}
			}
		} catch( const Ort::Exception &error) {
			throw OperationError( ErrorKind::INFERENCE_FAILED, static_cast<std::uint32_t>( error.GetOrtErrorCode())) ;
		}
	}
	EngineOptions recognitionOptions = options ; // 同じParakeet weightをCPUで一度だけ開く
	recognitionOptions.backend = Backend::CPU ;
	recognitionOptions.cpuFallback = false ;
	recognitionOptions.diarization = false ;
	recognitionOptions.autoLanguage = false ;
	ParakeetEngine parakeet ; // 既存の有界な逐次窓認識を使う
	const auto	   collect =
		//------------------------------------------------------------------------------
		/**
		 * @brief 1波形の文字起こしを、対応する試用窓の本文へ集約する
		 * @param[in] index packed窓の番号。偶数はA、奇数はB
		 * @param[in] window packed PCMの借用時刻範囲
		 * @param[in] recognition この窓の認識結果。同期呼出し中だけ借用
		 */
		//------------------------------------------------------------------------------
		[&review]( const std::size_t index, const AsrSampleWindow window, const Recognition &recognition)
		{
			static_cast<void>( window) ;
			auto &text = review.clips.at( index / 2).text[index % 2] ; // 該当窓と波形の本文
			// 同じ波形のVAD区間を、窓の順序のまま比較本文へまとめる
			for( const auto &segment : recognition.segments) {
				// 診断表示を有界に保ちUTF-8を途中で切断しない
				if( segment.text.size() > K_MAX_TRACK_TEXT - text.size()) {
					break ;
				}
				text += segment.text ;
			}
		} ;
	static_cast<void>( parakeet.transcribeReferenceWindows( packed, recognitionOptions, windows, stop, {}, collect)) ;
	return review ;
}

} // namespace koefude
