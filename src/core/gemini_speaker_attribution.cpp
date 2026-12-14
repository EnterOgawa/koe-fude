//------------------------------------------------------------------------------
/**
 * Copyright (c) 2026 Shunji Ogawa.
 * SPDX-License-Identifier: MIT
 *
 * @file gemini_speaker_attribution.cpp
 * @brief Geminiの窓内話者番号を録音全体の話者番号に対応付けます
 * @version 1.3.0
 * @date 2026/12/14
 * @author Shunji Ogawa
 * @par 更新履歴
 * <pre>
 * 1.3.0 Shunji Ogawa 2026/12/14 新規作成
 * 1.3.0 Shunji Ogawa 2026/12/14 関数の契約と分岐の説明を規約に合わせて整備
 * </pre>
 */
//------------------------------------------------------------------------------
#include "core/api_audio_transcription.h"
#include "core/gemini_audio_wire.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace koefude {
namespace {
constexpr int		   K_SPEAKERS_PER_WINDOW = 8 ; // Google応答で受理する窓内話者番号の個数
constexpr std::int64_t K_REFERENCE_MIN_MS = 750 ; // 同じ話者と照合するための最小共有時間
constexpr std::int64_t K_CONTIGUOUS_GAP_MS = 500 ; // 同じ話者でも長い無音は別の表示行へ分ける
using GoogleSpeakers = std::array<int, K_SPEAKERS_PER_WINDOW> ; // 0は未確定、その他は録音内番号
using SpeakerTime = std::array<std::int64_t, K_SPEAKERS_PER_WINDOW> ; // 窓内話者別の累計ms

//------------------------------------------------------------------------------
/**
 * @brief PC内の推定から一人だけが有効な時間範囲を求めます
 * @param[in] turns 呼出し中に借用する録音基準msの検証済み半開区間
 * @return 話者が一人だけ活動する録音基準msの所有半開区間。別話者の重なりと無音は除きます
 */
//------------------------------------------------------------------------------
std::vector<SpeakerTurn> singleSpeakerRanges( std::span<const SpeakerTurn> turns)
{
	/** @brief PC内推定の有効話者集合を更新する一端点です */
	struct Point {
		/// 元録音の経過時刻（ms）
		std::int64_t time ;
		/// PC内処理が生成した録音内ID
		int			 speaker ;
		/// 開始なら1、終了なら-1
		int			 delta ;
	} ;
	std::vector<Point> points ; // 推定区間の2端点だけを時刻順へ並べる所有配列
	points.reserve( turns.size() * 2) ;
	// 各区間を半開区間とし、開始と終了の時刻を集めます
	for( const auto &turn : turns) {
		points.push_back( {turn.startMs, turn.speaker, 1}) ;
		points.push_back( {turn.endMs, turn.speaker, -1}) ;
	}
	std::ranges::sort( points, {}, &Point::time) ;
	std::map<int, int>		 active ; // 話者ごとに現在有効な区間の深さ
	std::vector<SpeakerTurn> single ; // 照合に使える単独話者の区間
	std::int64_t			 previous = 0 ; // 直前に適用した端点の時刻
	// 同じ時刻の端点間ではゼロ長の範囲を作りません
	for( const auto &point : points) {
		// 複数話者が有効だった時間を番号照合の根拠にしません
		if( previous < point.time && active.size() == 1) {
			single.push_back( {previous, point.time, active.begin()->first}) ;
		}
		auto &depth = active[point.speaker] ; // 同時に有効な同一clusterの重複数
		depth += point.delta ;
		// 同時刻の増減を適用した後の集合だけを次の正の長さの区間で使います
		if( depth == 0) {
			active.erase( point.speaker) ;
		}
		previous = point.time ;
	}
	return single ;
}

//------------------------------------------------------------------------------
/**
 * @brief 窓のGoogle話者を、先行窓で対応を確認した録音内番号に照合します
 * @param[in] words 借用する、窓内msとUTF-8範囲を検証済みの語列。Google話者IDは0～7
 * @param[in] base 窓の元録音での開始時刻（ms）
 * @param[in] reference 借用する録音基準msの単独話者区間。時刻順かつ非重複
 * @param[in,out] owners PC内話者IDと録音内のGoogle話者番号の対応。競合済みは0
 * @param[in,out] next 最初の有効窓で初出順に割り当てる次の1始まり話者番号。割当てごとに加算
 * @return Google窓内話者ごとの録音内番号。初窓以降はPC内参照との共有時間で照合し、未確定は0
 */
//------------------------------------------------------------------------------
GoogleSpeakers matchSpeakers( std::span<const ApiAudioSpeakerToken> words, std::int64_t base,
							 std::span<const SpeakerTurn> reference, std::map<int, int> &owners, int &next)
{
	std::map<int, SpeakerTime> overlap ; // PC側のclusterとGoogleの窓内話者の共有時間
	SpeakerTime				   duration{} ; // Google話者ごとの時刻付き発話時間
	auto					   first = std::ranges::partition_point( reference,
		//------------------------------------------------------------------------------
		/**
		 * @brief 窓より前に終わったPC内参照を検索で飛ばします
		 * @param[in] turn PC内の単独発話
		 * @return 発言区間の終端が窓の開始時刻以前ならtrue、それ以外はfalse
		 */
		//------------------------------------------------------------------------------
		[base]( const SpeakerTurn &turn)
		{
			return turn.endMs <= base ;
		}) ; // 時刻が前進する語からは参照の先頭も前進します
	// 検証済みの語ごとに、単独話者の参照と重なる時間を数えます
	for( const auto &word : words) {
		const auto start = base + word.startMs ; // 元録音での語開始時刻
		const auto end = base + word.endMs ; // 元録音での語終了時刻
		const auto speaker = static_cast<std::size_t>( word.speaker) ; // 0～7の配列添字
		duration[speaker] += end - start ;
		// 語より前に終わった区間は以後も重なりません
		while( first != reference.end() && first->endMs <= start) {
			++first ;
		}
		// この語に重なる単独発話の参照だけを走査します
		for( auto turn = first; turn != reference.end() && turn->startMs < end; ++turn) {
			overlap[turn->speaker][speaker] += std::min( end, turn->endMs) - std::max( start, turn->startMs) ;
		}
	}
	GoogleSpeakers numbers{} ; // 検証できない窓内話者の既定値は未確定
	// 最初の有効な窓では同じGoogle応答内の初出順で録音内番号を決めます
	if( next == 1) {
		// 語の順序は検証済みなので、話者番号も同じ初出順で再現できます
		for( const auto &word : words) {
			auto &number = numbers[static_cast<std::size_t>( word.speaker)] ; // 当該窓内話者への番号
			// 既出の話者には同じ番号を使います
			if( number == 0) {
				number = next++ ;
			}
		}
	} else {
		std::array<std::map<int, std::int64_t>, K_SPEAKERS_PER_WINDOW> votes ; // 過去に照合できた録音内番号別の時間
		// 先行窓で確認済みの参照だけから候補を集計します
		for( const auto &[local, shares] : overlap) {
			const auto owner = owners.find( local) ; // 既知・競合済み・未知の確認
			// 未確認か競合済みのclusterへ過去の番号を割り当てません
			if( owner == owners.end() || owner->second == 0) {
				continue ;
			}
			// 窓内話者ごとに同じ録音内番号への重なりだけを合計します
			for( std::size_t i = 0; i < shares.size(); ++i) {
				votes[i][owner->second] += shares[i] ;
			}
		}
		// 過去の番号が十分な時間を占め、他候補より明確に優勢な場合だけ使います
		for( std::size_t i = 0; i < votes.size(); ++i) {
			std::int64_t total = 0 ; // 対応候補のある時間の合計
			std::int64_t best = 0 ; // 一位候補の時間
			int			 number = 0 ; // 一位候補の録音内番号
			// 最大値と候補全体の時間を同じ走査で求めます
			for( const auto &[id, ms] : votes[i]) {
				total += ms ;
				// 同点は後段の優勢条件を満たしません
				if( ms > best) {
					best = ms ;
					number = id ;
				}
			}
			// 発話全体の20%以上と既知候補の75%以上を同時に要求します
			if( best >= K_REFERENCE_MIN_MS && best * 5 >= duration[i] && best * 4 >= total * 3) {
				numbers[i] = number ;
			}
		}
		const auto candidates = numbers ; // 競合判定の途中で元候補を消さない参照
		// 同じ窓でGoogleが区別した二人を、一人の番号へ統合しません
		for( auto &number : numbers) {
			// 競合側はどちらも未確定に戻します
			if( number != 0 && std::ranges::count( candidates, number) > 1) {
				number = 0 ;
			}
		}
	}
	// 複数のPC内clusterが同じ人に過分割された場合も、十分に一致したものを次窓で使えます
	for( const auto &[local, shares] : overlap) {
		const auto	 best = std::ranges::max_element( shares) ; // このPC内話者と最も重なったGoogle話者
		const auto	 number = numbers[static_cast<std::size_t>( best - shares.begin())] ; // 照合済みの録音内番号
		std::int64_t total = 0 ; // このPC内話者と重なった語の総時間
		// 競合を除くため全候補への時間を合計します
		for( const auto ms : shares) {
			total += ms ;
		}
		// 750msかつ80%以上が同じ照合済み話者に一致したPC内clusterだけを登録します
		if( number != 0 && *best >= K_REFERENCE_MIN_MS && *best * 5 >= total * 4) {
			const auto [entry, inserted] = owners.try_emplace( local, number) ; // 他窓での一致も保持します
			// 窓間で矛盾した参照は以後の照合に使いません
			if( !inserted && entry->second != number) {
				entry->second = 0 ;
			}
		}
	}
	return numbers ;
}

//------------------------------------------------------------------------------
/**
 * @brief 全文の語時刻がある窓の表示用範囲に、一致を確認できた話者だけを重ねます
 * @param[in] chunk 呼出し中に借用する、窓の語時刻と話者付き語を持つ検証済み応答
 * @return 窓内msとUTF-8半開byte範囲を持つ所有語列。話者は窓内IDまたは-1、全語時刻がなければ空
 */
//------------------------------------------------------------------------------
std::vector<ApiAudioSpeakerToken> timedText( const ApiAudioChunkResult &chunk)
{
	std::vector<ApiAudioSpeakerToken> ranges ; // 各語の全本文範囲と表示時刻
	ranges.reserve( chunk.tokens.size()) ;
	std::size_t start = 0 ; // 全語時刻側の直前のUTF-8終端
	auto		labeled = chunk.speakerTokens.begin() ; // 話者付きの語だけを同じ順に走査
	// 話者情報がなくても、検証済みの単語時刻と本文範囲は表示に使います
	for( const auto &word : chunk.tokens) {
		// この語より前の話者付き語は以後の候補になりません
		while( labeled != chunk.speakerTokens.end() && labeled->textEnd <= start) {
			++labeled ;
		}
		const bool matches = labeled != chunk.speakerTokens.end() && labeled->textBegin >= start &&
							 labeled->textEnd <= word.textEnd && labeled->startMs == word.startMs &&
							 labeled->endMs == word.endMs ; // 本文範囲と実時刻が同じ語だけを結びます
		ranges.push_back( {word.startMs, word.endMs, start, word.textEnd, matches ? labeled->speaker : -1}) ;
		start = word.textEnd ;
	}
	return ranges ;
}
} // namespace

//------------------------------------------------------------------------------
/**
 * @brief Google話者付き応答を元本文を保持した録音全体の表示行に変換します
 * @param[in] record 呼出し中だけ借用する検証済みのGemini話者分離計画、PC内参照、完全応答prefix
 * @param[out] nativeTurns NULL可。呼出し元所有の区間を録音内ms・0始まりIDの確定区間へ置き換えます
 * 確定区間がなければ空になり、行上限で拒否したときは呼出し前の値を保ちます
 * @return 元順のUTF-8本文と録音内msを持つ所有表示行。確定話者は1始まり、未確定行は話者欄が空です
 * @throws OperationError 表示行の上限を超えた場合
 */
//------------------------------------------------------------------------------
std::vector<TranscriptLine> assembleGeminiSpeakerTranscript( const ApiAudioRecord	 &record,
															std::vector<SpeakerTurn> *nativeTurns)
{
	const auto		   reference = singleSpeakerRanges( record.plan.speakerReference) ; // 録音全体で一度だけ作る参照
	std::map<int, int> owners ; // 先行窓で確認したPC内話者と録音内番号
	int				   next = 1 ; // 最初の有効な窓で採用する1始まり番号
	std::vector<TranscriptLine> lines ; // 完全応答の表示行
	// 完全応答だけを保存された窓順で組み立てます
	for( std::size_t index = 0; index < record.chunks.size(); ++index) {
		const auto &chunk = record.chunks[index] ; // 窓の完全な原文と検証済み語
		// 失敗または明示された空応答には表示行を追加しません
		if( !chunk.complete || chunk.text.empty()) {
			continue ;
		}
		const auto &window = record.plan.windows[index] ; // 元録音の送信範囲
		const auto	base = static_cast<std::int64_t>( window.begin / 16) ; // 元録音での窓開始ms
		const auto	end = static_cast<std::int64_t>( (window.end + 15) / 16) ; // 元録音での窓終了ms
		const auto	numbers = matchSpeakers( chunk.speakerTokens, base, reference, owners, next) ; // 窓内番号の照合値
		const auto	firstLine = lines.size() ; // 別の送信窓に属する表示行を結合しません
		const std::string_view text = chunk.text ; // 手を加えない元本文
		const auto			   append =
			//------------------------------------------------------------------------------
			/**
			 * @brief 語や未確定部分を元順に追加し、同じ窓・話者で間隔が500ms以内なら一行にまとめます
			 * @param[in] part 借用する元本文のUTF-8範囲。空は無視し、表示行へ複製します
			 * @param[in] beginMs 元録音での開始時刻（ms）
			 * @param[in] endMs 元録音での終了時刻（ms）
			 * @param[in] number 1始まり話者番号、0は未確定
			 * @throws OperationError 新規表示行の追加が行数上限を超える場合
			 */
			//------------------------------------------------------------------------------
			[&]( std::string_view part, std::int64_t beginMs, std::int64_t endMs, int number)
			{
				// 空の文字範囲は表示行へ加えません
				if( part.empty()) {
					return ;
				}
				// 同じ話者だけを一行にまとめ、途中の不明範囲を別話者に吸収しません
				if( lines.size() > firstLine && beginMs - lines.back().endMs <= K_CONTIGUOUS_GAP_MS &&
				   (lines.back().speakers.empty() ? 0 : lines.back().speakers.front()) == number) {
					lines.back().text += part ;
					lines.back().endMs = endMs ;
					return ;
				}
				// 履歴と同じ表示区間の上限を維持します
				if( lines.size() >= K_MAXIMUM_SEGMENTS) {
					throw OperationError( ErrorKind::RESULT_TOO_LARGE) ;
				}
				TranscriptLine line{beginMs, endMs, {}, std::string( part)} ; // 元本文の新しい範囲
				// 確定した番号だけを行の話者にします
				if( number != 0) {
					line.speakers.push_back( number) ;
				}
				lines.push_back( std::move( line)) ;
			} ;
		std::size_t cursor = 0 ; // これまで出力した元本文のUTF-8終端
		auto		previous = base ; // 出力済みの最後の時刻
		const auto	allWords = timedText( chunk) ; // 全語時刻がある窓は話者なしの語も時刻を保つ
		const auto	ranges = allWords.empty() ? std::span<const ApiAudioSpeakerToken>( chunk.speakerTokens)
											  : std::span<const ApiAudioSpeakerToken>( allWords) ; // 表示に使う語
		// 検証済みの語と語の間にある本文も、読み飛ばさず元順に追加します
		for( const auto &word : ranges) {
			const auto gap = text.substr( cursor, word.textBegin - cursor) ; // 話者付きの語より前の元本文
			const auto number =
				word.speaker < 0 ? 0 : numbers[static_cast<std::size_t>( word.speaker)] ; // 録音内番号、0は未確定
			// 区切りだけなら現在の行か最初の語に含め、欠落した本文は未確定で残します
			if( isGeminiTextSeparator( gap)) {
				// 最初の語より前に区切りだけがあれば、その語とまとめます
				if( lines.size() == firstLine) {
					append( gap, base + word.startMs, base + word.startMs, number) ;
				} else {
					lines.back().text += gap ;
				}
			} else {
				append( gap, previous, base + word.startMs, 0) ;
			}
			append( text.substr( word.textBegin, word.textEnd - word.textBegin), base + word.startMs, base + word.endMs,
				   number) ;
			cursor = word.textEnd ;
			previous = base + word.endMs ;
		}
		const auto trailing = text.substr( cursor) ; // 末尾の元本文
		// 末尾が区切りだけなら最後の表示行に付け、本文であれば未確定で残す
		if( lines.size() > firstLine && isGeminiTextSeparator( trailing)) {
			lines.back().text += trailing ;
		} else {
			append( trailing, previous, end, 0) ;
		}
	}
	// 履歴へ返す話者区間を呼出し前の値から置き換えます
	if( nativeTurns) {
		nativeTurns->clear() ;
	}
	// 未確定と話者付きの根拠を、表示行で実際に採用した区間に合わせます
	for( auto &line : lines) {
		// 不明範囲には音響区間を作りません
		if( line.speakers.empty()) {
			line.attribution.kind = AttributionKind::UNASSIGNED ;
			continue ;
		}
		line.attribution = {AttributionKind::SINGLE_SPEAKER, {{line.startMs, line.endMs, line.speakers}}} ;
		// 履歴の話者区間には同じ表示行の話者と時刻を保持します
		if( nativeTurns) {
			nativeTurns->push_back( {line.startMs, line.endMs, line.speakers.front() - 1}) ;
		}
	}
	return lines ;
}
} // namespace koefude
