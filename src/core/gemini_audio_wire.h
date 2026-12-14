//------------------------------------------------------------------------------
/**
 * Copyright (c) 2026 Shunji Ogawa.
 * SPDX-License-Identifier: MIT
 *
 * @file gemini_audio_wire.h
 * @brief Gemini Transcribeの音声一窓の要求生成と応答検証を定義します
 * @version 1.3.0
 * @date 2026/12/14
 * @author Shunji Ogawa
 *
 * @par 更新履歴
 * <pre>
 * VerNo. author        update      comment
 * 1.3.0  Shunji Ogawa  2026/12/14  新規作成
 * 1.3.0  Shunji Ogawa  2026/12/14  ADR1473の話者指定と語ごとの話者照合を追加
 * </pre>
 */
//------------------------------------------------------------------------------
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "core/api_audio_transcription.h"

namespace koefude {

constexpr std::size_t			  K_GEMINI_AUDIO_BODY_LIMIT = 26'000'000 ; // Base64と設定を含む要求本文のbyte上限
constexpr std::size_t			  K_GEMINI_AUDIO_RESPONSE_LIMIT = 8 * 1024 * 1024 ; // 語注釈を含む応答本文のbyte上限

//------------------------------------------------------------------------------
/**
 * @brief 日本語の逐語本文と語時刻を求める保存無効の同期Interactions要求を作ります
 * @param[in] wav 呼出し中だけ借用する16kHz mono PCM16の最小WAV。一窓1sampleから600秒まで
 * @param[in] speakerDiarization trueの場合だけ同じ窓にGoogleの話者分離を要求します
 * @return 認証やファイル情報を含まない所有UTF-8 JSON。送信は行いません
 * @throws OperationError WAVの形式・長さが不正な場合、またはBase64変換が失敗した場合
 */
//------------------------------------------------------------------------------
[[nodiscard]] std::string		  makeGeminiAudioBody( std::string_view wav, bool speakerDiarization = false) ;

//------------------------------------------------------------------------------
/**
 * @brief Geminiの完了応答から原文、窓全体の語時刻、要求時の語別話者を独立に取り出します
 * @param[in] response 呼出し中だけ借用する一窓のHTTP終端とUTF-8応答本文
 * @param[in] sentSamples 当窓に実際に含めた16kHz monoのsample数
 * @param[in] speakerDiarization 送信時にGoogleの話者分離を指定した窓だけtrue
 * @return 所有する原文と全語対応時の語列。話者は窓内ms・UTF-8半開byte範囲を検証した語だけを返します
 * 通信失敗・未完了・本文不正では本文と語情報を返さず、送信試行の有無と数値診断を保持します
 */
//------------------------------------------------------------------------------
[[nodiscard]] ApiAudioChunkResult parseGeminiAudioResponse( const ApiAudioHttpResponse &response,
														   std::uint64_t sentSamples, bool speakerDiarization = false) ;

//------------------------------------------------------------------------------
/**
 * @brief 逐次照合と表示で共通の区切りを判定します
 * @param[in] text 本文から借用するUTF-8範囲
 * @return 空または許可された空白・約物だけならtrue
 */
//------------------------------------------------------------------------------
[[nodiscard]] bool				  isGeminiTextSeparator( std::string_view text) noexcept ;

} // namespace koefude
