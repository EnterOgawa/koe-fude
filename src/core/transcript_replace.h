//------------------------------------------------------------------------------
/**
 * Copyright (c) 2026 Shunji Ogawa.
 * SPDX-License-Identifier: MIT
 *
 * @file transcript_replace.h
 * @brief 録音の原文へ適用する文字置換を定義します
 * @version 1.3.0
 * @date 2026/12/14
 * @author Shunji Ogawa
 * @par 更新履歴
 * <pre>
 * VerNo.  author        update      comment
 * 1.3.0   Shunji Ogawa  2026/12/14  新規作成
 * 1.3.0 Shunji Ogawa 2026/12/14 関数の契約と分岐の説明を規約に合わせて整備
 * </pre>
 */
//------------------------------------------------------------------------------
#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace koefude {

struct Transcript ; // 置換前の文字起こし結果

inline constexpr std::size_t K_MAXIMUM_TRANSCRIPT_REPLACEMENTS = 32 ; // 一録音の規則数上限
inline constexpr std::size_t K_MAXIMUM_REPLACEMENT_BYTES = 1024 ; // 規則の各UTF-8文字列のbyte上限

/** @brief 一発言の本文に適用する完全一致置換です */
struct TranscriptReplacement {
	/// 検索する空でないUTF-8文字列
	std::string from ;
	/// 置き換える空でないUTF-8文字列
	std::string to ;
} ;

using TranscriptReplacements = std::vector<TranscriptReplacement> ; // 利用者が確定した順の規則

//------------------------------------------------------------------------------
/**
 * @brief 規則の長さ、Unicode、改行禁止、変更の有無を検証します
 * @param[in] rule 呼出し中に借用するUTF-8の検索文字列と置換文字列
 * @return 各文字列が1～1024byteの有効なUTF-8で、NULと改行文字を含まず互いに異なればtrue、それ以外はfalse
 */
//------------------------------------------------------------------------------
[[nodiscard]] bool		  validTranscriptReplacement( const TranscriptReplacement &rule) noexcept ;

//------------------------------------------------------------------------------
/**
 * @brief 一つの本文に登録順で完全一致置換を適用します
 * @param[in] text 呼出し中に借用する一発言または一話者分のUTF-8本文
 * @param[in] rules 呼出し中に借用する適用順の検証済み規則
 * @return byte単位の非重複一致を置換した所有UTF-8。規則が空または一致がなければ同じ本文を返します
 * @throws OperationError 一致箇所を置換した本文が8MiBを超える場合
 */
//------------------------------------------------------------------------------
[[nodiscard]] std::string applyTranscriptReplacements( std::string_view						 text,
													  std::span<const TranscriptReplacement> rules) ;

//------------------------------------------------------------------------------
/**
 * @brief 既存規則を適用した原文で最終規則の一致数と全体の出力量を検証します
 * @param[in] source 呼出し中に借用する時刻・話者付きの不変の認識結果
 * @param[in] rules 呼出し中に借用する、件数を数える最終規則を含む検証済み規則
 * @return 最終規則の発言ごとの非重複一致数。規則が空または一致がなければ0
 * @throws OperationError 規則数が32件を超えるか、置換後のUTF-8本文合計が8MiBを超える場合
 */
//------------------------------------------------------------------------------
[[nodiscard]] std::size_t countTranscriptReplacement( const Transcript					   &source,
													 std::span<const TranscriptReplacement> rules) ;

} // namespace koefude
