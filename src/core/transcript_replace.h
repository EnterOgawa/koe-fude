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
 * @param[in] rule 署名や話者名を含めない検索文字列と置換文字列
 * @return 異なる非空の単一行の組ならtrue。変換失敗ならfalse
 */
//------------------------------------------------------------------------------
[[nodiscard]] bool		  validTranscriptReplacement( const TranscriptReplacement &rule) noexcept ;

//------------------------------------------------------------------------------
/**
 * @brief 一つの本文に登録順で完全一致置換を適用します
 * @param[in] text 一発言または表示時の一話者本文のUTF-8
 * @param[in] rules 適用順の検証済み規則。空なら本文を複製します
 * @return 置換後のUTF-8。挿入した字を同じ規則で再検索しません
 * @throws OperationError 本文上限を超過した場合
 */
//------------------------------------------------------------------------------
[[nodiscard]] std::string applyTranscriptReplacements( std::string_view						 text,
													  std::span<const TranscriptReplacement> rules) ;

//------------------------------------------------------------------------------
/**
 * @brief 既存規則を適用した原文で最終規則の一致数と全体の出力量を検証します
 * @param[in] source 時刻と話者を持つ不変の認識結果
 * @param[in] rules 新しい最終規則を含む検証済み規則。空なら一致なし
 * @return 最後の規則による非重複の置換件数。発言の境界をまたぎません
 * @throws OperationError 規則数または全本文の上限を超過した場合
 */
//------------------------------------------------------------------------------
[[nodiscard]] std::size_t countTranscriptReplacement( const Transcript					   &source,
													 std::span<const TranscriptReplacement> rules) ;

} // namespace koefude
