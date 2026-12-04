//------------------------------------------------------------------------------
/**
 * Copyright (c) 2026 Shunji Ogawa.
 * SPDX-License-Identifier: MIT
 *
 * @file clear_voice.cpp
 * @brief 長時間録音を有界な窓に分けて声を聞き取りやすくする
 * @version 1.2.0
 * @date 2026/12/03
 * @author Shunji Ogawa
 *
 * @par 更新履歴
 * <pre>
 * 1.2.0 Shunji Ogawa 2026/12/03 新規作成
 * </pre>
 */
//------------------------------------------------------------------------------
#include "inference/clear_voice.h"
#include "platform/temporary_store.h"
#include <kiss_fftr.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

namespace koefude {
namespace {

constexpr int		  K_FFT_SIZE = 512 ; // 32 msの分析窓
constexpr int		  K_HOP = 128 ; // 8 msごとに周波数成分を取得
constexpr int		  K_BINS = K_FFT_SIZE / 2 + 1 ; // 実FFTの非負周波数
constexpr std::size_t K_QUIET_WINDOW = K_SAMPLE_RATE / 4 ; // 雑音推定の250 ms区間
constexpr std::size_t K_NOISE_PERIOD = 40 * K_QUIET_WINDOW ; // 静かな区間を選ぶ10秒幅
constexpr std::size_t K_MAX_NOISE_PERIODS = 256 ; // 長時間入力の雑音推定上限
constexpr std::size_t K_BLOCK = 24 * K_SAMPLE_RATE ; // 一度に書き出すsample数
constexpr std::size_t K_MARGIN = 2 * K_SAMPLE_RATE ; // 前後フィルターと時間平滑化の境界余裕
constexpr float		  K_PEAK_CEILING = 0.8912509F ; // -1 dBFS
constexpr float		  K_MAX_BOOST = 1.4125375F ; // +3 dB

using Spectrum = std::array<kiss_fft_cpx, K_BINS> ;
using SpectrumPower = std::array<float, K_BINS> ;
using FftBuffer = std::array<float, K_FFT_SIZE> ;

/** @brief 既存の一時領域を所有し、読込み時に確定した全録音共通のgainを適用します */
class EnhancedAudio final : public IAudioSource {
	public:
	//------------------------------------------------------------------------------
	/**
	 * @brief クリアボイスで書込み済みのsample数を返す
	 * @return 16 kHz monoのfloat sample数
	 */
	//------------------------------------------------------------------------------
	[[nodiscard]] std::uint64_t size() const noexcept override
	{
		return file_.size() / sizeof(float) ;
	}

	//------------------------------------------------------------------------------
	/**
	 * @brief 指定した位置から読み、同一gainを適用する
	 * @param[in] offset 元の時刻軸でのsample位置
	 * @param[out] destination 読み込むsample範囲。失敗時は内容未確定
	 * @throws OperationError 範囲外または一時領域のI/O異常
	 */
	//------------------------------------------------------------------------------
	void read( const std::uint64_t offset, const std::span<float> destination) const override
	{
		// byte位置への変換前にsample範囲を検証する
		if( offset > size() || destination.size() > size() - offset) {
			throw OperationError( ErrorKind::INTERNAL) ;
		}
		file_.read( offset * sizeof(float), std::as_writable_bytes( destination)) ;
		// 設定済みの全体gainを全sampleへ適用する
		for( auto &sample : destination) {
			sample *= gain_ ;
		}
	}

	//------------------------------------------------------------------------------
	/**
	 * @brief レベル調整前の処理済みPCMを順に書き出す
	 * @param[in] samples 有限の処理済みsample。同期呼出し中だけ借用
	 * @throws OperationError 一時領域の容量不足またはI/O異常
	 */
	//------------------------------------------------------------------------------
	void append( const std::span<const float> samples)
	{
		file_.append( std::as_bytes( samples)) ;
	}

	//------------------------------------------------------------------------------
	/**
	 * @brief 読み出す全sampleへ適用する共通のgainを確定する
	 * @param[in] gain 全録音のエネルギーとpeakの検査で決めた正の倍率
	 */
	//------------------------------------------------------------------------------
	void setGain( const float gain) noexcept
	{
		gain_ = gain ;
	}

	private:
	/// ユーザー専用で削除予約された一時PCM
	TemporaryFile file_ ;
	/// 全体のレベル補償とpeak制限に使う倍率
	float		  gain_ = 1.0F ;
} ;

//------------------------------------------------------------------------------
/**
 * @brief 90 Hzの2次Butterworthハイパスを前後に掛け、時間軸のずれを抑える
 * @param[in,out] samples 一つの区間と余裕分のsample。各位置を置き換える
 */
//------------------------------------------------------------------------------
void highPass( const std::span<float> samples)
{
	constexpr double K = 0.01767329854735016 ; // tan(pi * 90 / 16000)
	constexpr double DENOMINATOR = 1.0 + std::numbers::sqrt2 * K + K * K ; // 係数を正規化
	constexpr double B0 = 1.0 / DENOMINATOR ; // 分子はB0 * (1 - 2z^-1 + z^-2)
	constexpr double A1 = 2.0 * (K * K - 1.0) / DENOMINATOR ; // 1sample遅延の帰還係数
	constexpr double A2 = (1.0 - std::numbers::sqrt2 * K + K * K) / DENOMINATOR ; // 2sample遅延の帰還係数

	// 両方向で同じフィルターを使い位相変化を打ち消す
	for( const bool reverse : {false, true}) {
		double x1 = reverse ? samples.back() : samples.front() ; // 端を一定とみなした入力の初期状態
		double x2 = x1 ; // 2sample前の入力
		double y1 = 0.0 ; // 1sample前のハイパス出力
		double y2 = 0.0 ; // 2sample前のハイパス出力
		// 現在方向の先頭から終端まで処理する
		for( std::size_t index = 0; index < samples.size(); ++index) {
			auto		&sample = samples[reverse ? samples.size() - 1 - index : index] ; // 元の時刻位置
			const double input = sample ; // 更新前の入力
			const double filtered = B0 * (input - 2.0 * x1 + x2) - A1 * y1 - A2 * y2 ; // 現時点の出力
			sample = static_cast<float>( filtered) ;
			x2 = x1 ;
			x1 = input ;
			y2 = y1 ;
			y1 = filtered ;
		}
	}
}

//------------------------------------------------------------------------------
/**
 * @brief 32 ms分をHann窓でFFTし、録音端では不足分を0で埋める
 * @param[in] fft 同期借用する順方向の実FFT
 * @param[in] input 読み込んだ区間のPCM
 * @param[in] start 区間先頭を0とした窓先頭のsample位置。負数可
 * @param[in] window 各sampleに掛ける固定窓係数
 * @return 0 HzからNyquistまでの複素周波数成分
 */
//------------------------------------------------------------------------------
[[nodiscard]] Spectrum analyze( const kiss_fftr_cfg fft, const std::span<const float> input, const int start,
							   const FftBuffer &window)
{
	FftBuffer frame{} ; // 区間外を0で埋める作業領域
	const int first = std::max( 0, -start) ; // 窓の最初の有効sample
	const int last = std::min( K_FFT_SIZE, static_cast<int>( input.size()) - start) ; // 末尾直後
	// 窓内の有効sampleに固定の重みを掛ける
	for( int index = first; index < last; ++index) {
		frame[index] = input[start + index] * window[index] ;
	}
	Spectrum bins ; // FFTが全要素を設定
	kiss_fftr( fft, frame.data(), bins.data()) ;
	return bins ;
}

//------------------------------------------------------------------------------
/**
 * @brief 複素FFT係数のパワーを計算する
 * @param[in] bin ひとつの周波数の実部と虚部
 * @return 正規化前の振幅の二乗
 */
//------------------------------------------------------------------------------
[[nodiscard]] float power( const kiss_fft_cpx bin) noexcept
{
	return bin.r * bin.r + bin.i * bin.i ;
}

//------------------------------------------------------------------------------
/**
 * @brief PCM区間の二乗和を求める
 * @param[in] samples 連続する有限のsample
 * @return sampleごとの二乗の合計。空なら0
 */
//------------------------------------------------------------------------------
[[nodiscard]] double energy( const std::span<const float> samples)
{
	double sum = 0.0 ; // 比較と共通gain計算で使う総エネルギー
	// 区間全体の二乗和をdoubleで蓄積する
	for( const double sample : samples) {
		sum += sample * sample ;
	}
	return sum ;
}

//------------------------------------------------------------------------------
/**
 * @brief 各10秒の静かな区間から雑音の周波数別中央値を求める
 * @param[in] audio 元PCM。録音全体に分散した最大256区間を読む
 * @param[in] fft 同期借用する順方向の実FFT
 * @param[in] window 分析窓
 * @param[in] stop 取消し要求
 * @param[in] progress 任意の同期進捗通知
 * @return 周波数方向に平滑化した雑音パワー。短い入力で推定できない場合は0
 */
//------------------------------------------------------------------------------
[[nodiscard]] SpectrumPower estimateNoise( const AudioData &audio, const kiss_fftr_cfg fft, const FftBuffer &window,
										  const std::stop_token stop, const ProgressCallback &progress)
{
	const auto				   total = audio.sampleCount() ; // view内のsample数
	const auto				   periods = total / K_NOISE_PERIOD + (total % K_NOISE_PERIOD != 0) ; // 末尾の短い区間を含む
	const auto				   selected = std::min<std::uint64_t>( periods, K_MAX_NOISE_PERIODS) ; // 実際に読む区間数
	const auto				   stride = periods / selected ; // 巨大なsample番号同士を掛けずに間隔を決める
	std::vector<SpectrumPower> observations ; // 最大256区間の静かなframeパワー
	observations.reserve( static_cast<std::size_t>( selected) * 3 * (K_QUIET_WINDOW / K_HOP)) ;
	std::vector<float> samples( K_NOISE_PERIOD) ; // 10秒を逐次読み込む

	// 録音全長へ分散した区間からエネルギーの低い窓を最大3個ずつ採取する
	for( std::uint64_t index = 0; index < selected; ++index) {
		checkCancelled( stop) ;
		const auto period = index * stride + index * (periods % selected) / selected ; // 元の10秒区間番号
		const auto start = period * K_NOISE_PERIOD ; // 元sample位置
		const auto length = static_cast<std::size_t>( std::min<std::uint64_t>( K_NOISE_PERIOD, total - start)) ;
		const auto part = std::span( samples).first( length) ; // 今回読み込む範囲
		audio.readSamples( start, part) ;
		std::array<std::pair<double, std::size_t>, K_NOISE_PERIOD / K_QUIET_WINDOW> quiet ; // energyと窓位置
		const auto count = length / K_QUIET_WINDOW ; // 完全な窓だけを推定に使う
		// 250 ms単位の二乗和で静かな候補を順位付けする
		for( std::size_t interval = 0; interval < count; ++interval) {
			const auto offset = interval * K_QUIET_WINDOW ; // 候補のsample位置
			quiet[interval] = {energy( part.subspan( offset, K_QUIET_WINDOW)), offset} ;
		}
		const auto take = std::min<std::size_t>( count, 3) ; // この区間から採取する窓数
		std::partial_sort( quiet.begin(), quiet.begin() + take, quiet.begin() + count) ;

		// 選んだ候補ごとに端の影響を除いたFFT frameを集める
		for( std::size_t candidate = 0; candidate < take; ++candidate) {
			const auto segment = part.subspan( quiet[candidate].second, K_QUIET_WINDOW) ; // 静かな250 ms
			highPass( segment) ;
			// 窓全体が候補内に入る位置だけを使う
			for( int position = K_HOP; position + K_FFT_SIZE + K_HOP <= static_cast<int>( segment.size());
				position += K_HOP) {
				const auto bins = analyze( fft, segment, position, window) ; // このframeの周波数成分
				auto	  &powers = observations.emplace_back() ; // 中央値集計に追加するframe
				std::transform( bins.begin(), bins.end(), powers.begin(), power) ;
			}
		}
		reportProgress( progress, Stage::CLEARING_VOICE, static_cast<int>( (index + 1) * 10 / selected)) ;
	}
	SpectrumPower median{} ; // 短い録音では雑音抑制を弱める
	// 完全な候補が取れない録音には推定値を作らない
	if( observations.empty()) {
		return median ;
	}
	std::vector<float> binPowers( observations.size()) ; // 一周波数分の中央値作業領域
	const auto		   middle = binPowers.begin() + binPowers.size() / 2 ; // 各周波数の同じ順位
	// 固定周波数ごとに静かなframe群の中央値を求める
	for( int bin = 0; bin < K_BINS; ++bin) {
		checkCancelled( stop) ;
		// 現周波数だけを中央値の作業領域へ集める
		for( std::size_t frame = 0; frame < observations.size(); ++frame) {
			binPowers[frame] = observations[frame][bin] ;
		}
		std::nth_element( binPowers.begin(), middle, binPowers.end()) ;
		median[bin] = *middle ;
	}
	SpectrumPower smoothed ; // 狭い周波数差による耳障りな変動を緩和した雑音パワー
	// 隣接周波数の小さな差を平滑化して雑音profileを確定する
	for( int bin = 0; bin < K_BINS; ++bin) {
		smoothed[bin] = 0.10F * median[std::max( 0, bin - 2)] + 0.23F * median[std::max( 0, bin - 1)] +
						0.34F * median[bin] + 0.23F * median[std::min( K_BINS - 1, bin + 1)] +
						0.10F * median[std::min( K_BINS - 1, bin + 2)] ;
	}
	return smoothed ;
}

//------------------------------------------------------------------------------
/**
 * @brief 一区間に雑音抑制を掛け、窓重ね合わせで同じ長さの波形へ戻す
 * @param[in,out] input 余裕分を含むPCM。ハイパス結果で上書きする
 * @param[in] forwardPlan 同期借用する順方向の実FFT
 * @param[in] inversePlan 同期借用する逆方向の実FFT
 * @param[in] window 分析・合成のHann係数
 * @param[in] noise 周波数ごとの雑音パワー
 * @param[in] presence 周波数ごとの声の明瞭さに関わる帯域の倍率
 * @param[in] stop 取消し要求
 * @return 同じsample数の処理済みPCM。全体の倍率調整前
 */
//------------------------------------------------------------------------------
[[nodiscard]] std::vector<float> enhance( const std::span<float> input, const kiss_fftr_cfg forwardPlan,
										 const kiss_fftr_cfg inversePlan, const FftBuffer &window,
										 const SpectrumPower &noise, const SpectrumPower &presence,
										 const std::stop_token stop)
{
	highPass( input) ;
	const int				   length = static_cast<int>( input.size()) ; // 呼出し側の固定block以内
	const int				   frameCount = (length + K_FFT_SIZE - 2) / K_HOP ; // 有効sampleに重なるFFT窓の数
	std::vector<Spectrum>	   spectra( frameCount) ; // 一区間分の周波数成分
	std::vector<SpectrumPower> masks( frameCount) ; // 同じ区間の時間平滑化前のgain
	// 最初と最後で録音外を0とし、全sampleを窓で覆う
	for( int frame = 0; frame < frameCount; ++frame) {
		checkCancelled( stop) ;
		const int start = (frame + 1) * K_HOP - K_FFT_SIZE ; // 現frame先頭のsample
		spectra[frame] = analyze( forwardPlan, input, start, window) ;
		// 声まで落とし過ぎないよう、各周波数の減衰を最大約6 dBに抑える
		for( int bin = 0; bin < K_BINS; ++bin) {
			const float signal = std::max( power( spectra[frame][bin]), 1.0e-14F) ; // 0除算を避けた信号パワー
			masks[frame][bin] = std::sqrt( std::max( 0.25F, 1.0F - 1.6F * noise[bin] / signal)) ;
		}
	}
	std::vector<float> output( input.size()) ; // 合成波形の加算先
	std::vector<float> normalizer( input.size()) ; // 窓の重なり数に応じた正規化係数
	// 近接frameのgain変動を抑えつつ元のsample位置に逆FFT結果を加算する
	for( int frame = 0; frame < frameCount; ++frame) {
		checkCancelled( stop) ;
		const auto &before2 = masks[std::max( 0, frame - 2)] ; // 16 ms手前のgain
		const auto &before1 = masks[std::max( 0, frame - 1)] ; // 8 ms手前のgain
		const auto &after1 = masks[std::min( frameCount - 1, frame + 1)] ; // 8 ms先のgain
		const auto &after2 = masks[std::min( frameCount - 1, frame + 2)] ; // 16 ms先のgain
		// 周波数ごとに平滑化したgainと明瞭さの倍率を掛ける
		for( int bin = 0; bin < K_BINS; ++bin) {
			const float gain = presence[bin] * (0.12F * (before2[bin] + after2[bin]) +
												0.23F * (before1[bin] + after1[bin]) + 0.30F * masks[frame][bin]) ;
			spectra[frame][bin].r *= gain ;
			spectra[frame][bin].i *= gain ;
		}
		FftBuffer restored ; // 逆FFTの標準化前のsample
		kiss_fftri( inversePlan, spectra[frame].data(), restored.data()) ;
		const int start = (frame + 1) * K_HOP - K_FFT_SIZE ; // 現frame先頭のsample
		const int end = std::min( K_FFT_SIZE, length - start) ; // 区間内に入る末尾直後
		// 区間内のsampleへだけ窓付きの波形を足す
		for( int index = std::max( 0, -start); index < end; ++index) {
			output[start + index] += restored[index] * window[index] ;
			normalizer[start + index] += window[index] * window[index] ;
		}
	}
	// 全sampleを窓の重なりとFFT長で正規化する
	for( std::size_t index = 0; index < output.size(); ++index) {
		output[index] /= normalizer[index] * K_FFT_SIZE ;
	}
	return output ;
}

} // namespace

//------------------------------------------------------------------------------
/**
 * @brief 16 kHz mono PCMの低域雑音を除き、抑制した背景音に対して声を聞き取りやすくする
 * @param[in] audio 元の正規化済みPCM。同期呼出し中だけ借用
 * @param[in] stop 同期前処理の取消し要求
 * @param[in] progress 任意の同期進捗通知
 * @return 同じsample数と元入力属性のPCM。一時領域は返却値が所有
 * @throws OperationError 取消し、PCM異常、空き容量不足、I/O異常
 */
//------------------------------------------------------------------------------
AudioData clearVoiceAudio( const AudioData &audio, const std::stop_token stop, const ProgressCallback &progress)
{
	checkCancelled( stop) ;
	const auto total = audio.sampleCount() ; // 元の16 kHz時刻軸の終端
	// 空入力は前処理を行わず、既存の認識処理へ委ねる
	if( total == 0) {
		return audio ;
	}
	reportProgress( progress, Stage::CLEARING_VOICE, 0) ;
	using Plan = std::unique_ptr<kiss_fftr_state, decltype(&kiss_fft_free)> ; // Kiss FFTの確保に対するRAII
	const Plan forwardPlan( kiss_fftr_alloc( K_FFT_SIZE, 0, nullptr, nullptr), &kiss_fft_free) ; // 分析
	const Plan inversePlan( kiss_fftr_alloc( K_FFT_SIZE, 1, nullptr, nullptr), &kiss_fft_free) ; // 合成
	// 片方でも確保できなければ資源エラーを返す
	if( !forwardPlan || !inversePlan) {
		throw std::bad_alloc() ;
	}
	FftBuffer window ; // 周期Hann窓
	// 窓全体の重みを一度だけ計算する
	for( int index = 0; index < K_FFT_SIZE; ++index) {
		window[index] = static_cast<float>( 0.5 - 0.5 * std::cos( 2.0 * std::numbers::pi * index / K_FFT_SIZE)) ;
	}
	SpectrumPower presence ; // 2300 Hzを中心とした最大2 dBの緩やかな強調
	// 非負の各周波数の増幅率を一度だけ計算する
	for( int bin = 0; bin < K_BINS; ++bin) {
		const auto hz = std::max( 1.0, static_cast<double>( bin * K_SAMPLE_RATE) / K_FFT_SIZE) ; // 対数用の周波数
		const auto distance = std::log2( hz / 2300.0) / 0.85 ; // 中心からのオクターブ距離
		presence[bin] = static_cast<float>( std::pow( 10.0, 0.1 * std::exp( -0.5 * distance * distance))) ;
	}
	const auto		   noise = estimateNoise( audio, forwardPlan.get(), window, stop, progress) ; // 全区間共通の雑音
	auto			   output = std::make_shared<EnhancedAudio>() ; // 完了まで公開しない一時PCM
	std::vector<float> input( K_BLOCK + 2 * K_MARGIN) ; // 有界な読込み領域
	double			   originalEnergy = 0.0 ; // 元録音で余裕分を除いたエネルギー
	double			   processedEnergy = 0.0 ; // 処理後で余裕分を除いたエネルギー
	float			   peak = 0.0F ; // gain調整前の処理済みpeak
	std::uint64_t	   begin = 0 ; // 次に確定する元sample位置
	// 各区間の端を前後の余裕分で延長し、中心だけを出力する
	while( begin < total) {
		checkCancelled( stop) ;
		const auto count = static_cast<std::size_t>( std::min<std::uint64_t>( total - begin, K_BLOCK)) ;
		const auto before = static_cast<std::size_t>( std::min<std::uint64_t>( begin, K_MARGIN)) ;
		const auto after = static_cast<std::size_t>( std::min<std::uint64_t>( total - begin - count, K_MARGIN)) ;
		const auto block = std::span( input).first( before + count + after) ; // 今回の読込み範囲
		audio.readSamples( begin - before, block) ;
		originalEnergy += energy( block.subspan( before, count)) ;
		const auto enhanced = enhance( block, forwardPlan.get(), inversePlan.get(), window, noise, presence, stop) ;
		const auto center = std::span( enhanced).subspan( before, count) ; // 境界の余裕分を除いた範囲
		processedEnergy += energy( center) ;
		// 出力を検証し全録音のpeakを測定する
		for( const auto sample : center) {
			// 非有限sampleは文字起こしや話者処理へ渡さない
			if( !std::isfinite( sample)) {
				throw OperationError( ErrorKind::INTERNAL) ;
			}
			peak = std::max( peak, std::abs( sample)) ;
		}
		output->append( center) ;
		begin += count ;
		reportProgress( progress, Stage::CLEARING_VOICE,
					   10 + static_cast<int>( 90.0 * (static_cast<double>( begin) / static_cast<double>( total)))) ;
	}
	checkCancelled( stop) ;
	// 無音を増幅せず、有音のレベル補償とpeak上限を同じ倍率で適用する
	if( processedEnergy > 0.0 && peak > 0.0F) {
		const auto matched = static_cast<float>( std::sqrt( originalEnergy / processedEnergy)) ; // RMS比
		output->setGain( std::min( {matched, K_MAX_BOOST, K_PEAK_CEILING / peak})) ;
	}
	return {{},
			std::move( output),
			audio.sampleLimit,
			audio.sourceRate,
			audio.sourceChannels,
			audio.sourceBytes,
			audio.aacProfile} ;
}

} // namespace koefude
