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
 * 1.3.0 Shunji Ogawa 2026/12/14 関数の契約と分岐の説明を規約に合わせて整備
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
 * @param[in] sentSamples 当窓で送信した16kHz monoのsample数。有効範囲は1 sampleから600秒分
 * @param[in] speakerDiarization 送信時にGoogleの話者分離を指定した窓だけtrue
 * @return 完了時はcomplete=trueと所有UTF-8原文を返します。明示的な空本文も有効です
 * 全語の対応が確定したときは窓内msの語時刻を、話者分離要求時は確定語の話者とUTF-8半開byte範囲も返します
 * 失敗時はcomplete=falseで本文と語列は空です。HTTP status、元通信または固定検証codeを保持し、
 * 課金状態は送信試行済みならOUTCOME_UNKNOWN、未試行ならNOT_SENTです
 */
//------------------------------------------------------------------------------
[[nodiscard]] ApiAudioChunkResult parseGeminiAudioResponse( const ApiAudioHttpResponse &response,
														   std::uint64_t sentSamples, bool speakerDiarization = false) ;

//------------------------------------------------------------------------------
/**
 * @brief 逐次照合と表示で共通の区切りを判定します
 * @param[in] text 本文から借用するUTF-8範囲
 * @return 空または許可された空白・約物だけならtrue、それ以外はfalse
 */
//------------------------------------------------------------------------------
[[nodiscard]] bool				  isGeminiTextSeparator( std::string_view text) noexcept ;

} // namespace koefude
