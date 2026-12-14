//------------------------------------------------------------------------------
/**
 * Copyright (c) 2026 Shunji Ogawa.
 * SPDX-License-Identifier: MIT
 *
 * @file transcript_replace.cpp
 * @brief 音声認識本文の完全一致置換を実装します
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
#include "core/transcript_replace.h"

#include "core/pipeline.h"
#include "core/types.h"
#include "platform/win_helpers.h"

namespace koefude {
namespace {

//------------------------------------------------------------------------------
/**
 * @brief 一回の規則による非重複の置換箇所を数えます
 * @param[in] text 呼出し中に借用する適用前のUTF-8本文
 * @param[in] search 呼出し中に借用する非空の検証済みUTF-8検索文字列
 * @return 本文でbyte一致した非重複の件数。一致がなければ0
 */
//------------------------------------------------------------------------------
std::size_t countMatches( const std::string_view text, const std::string_view search)
{
	std::size_t count = 0 ; // 一致した回数
	auto		position = text.find( search) ; // 現在の一致の先頭byte
	// 一致の直後から次を探し、文字範囲の重複を防ぐ
	while( position != std::string_view::npos) {
		++count ;
		position = text.find( search, position + search.size()) ;
	}
	return count ;
}

} // namespace

//------------------------------------------------------------------------------
/**
 * @brief 規則の長さ、Unicode、改行禁止、変更の有無を検証します
 * @param[in] rule 呼出し中に借用するUTF-8の検索文字列と置換文字列
 * @return 各文字列が1～1024byteの有効なUTF-8で、NULと改行文字を含まず互いに異なればtrue、それ以外はfalse
 */
//------------------------------------------------------------------------------
bool validTranscriptReplacement( const TranscriptReplacement &rule) noexcept
{
	// 無変更や長すぎる文字列を履歴に追加しない
	if( rule.from.empty() || rule.to.empty() || rule.from == rule.to || rule.from.size() > K_MAXIMUM_REPLACEMENT_BYTES ||
	   rule.to.size() > K_MAXIMUM_REPLACEMENT_BYTES) {
		return false ;
	}
	try {
		// 見出しや本文内の行構造を作る文字を受理しない
		constexpr std::wstring_view lineBreaks{L"\0\r\n\v\f\x85\x2028\x2029", 8} ; // NULを含む禁止文字
		return toWide( rule.from).find_first_of( lineBreaks) == std::wstring::npos &&
			   toWide( rule.to).find_first_of( lineBreaks) == std::wstring::npos ;
	} catch( ...) {
		return false ; // 不正UTF-8や変換失敗を検証結果へ変換する
	}
}

//------------------------------------------------------------------------------
/**
 * @brief 一つの本文に登録順で完全一致置換を適用します
 * @param[in] text 呼出し中に借用する一発言または一話者分のUTF-8本文
 * @param[in] rules 呼出し中に借用する適用順の検証済み規則
 * @return byte単位の非重複一致を置換した所有UTF-8。規則が空または一致がなければ同じ本文を返します
 * @throws OperationError 一致箇所を置換した本文が8MiBを超える場合
 */
//------------------------------------------------------------------------------
std::string applyTranscriptReplacements( const std::string_view text, const std::span<const TranscriptReplacement> rules)
{
	std::string current( text) ; // 前の規則までを適用した本文
	// 一つの規則の検索はその適用前の本文だけで行う
	for( const auto &rule : rules) {
		const auto count = countMatches( current, rule.from) ; // 非重複の置換箇所数
		// 未出現の規則では本文を複製し直さない
		if( count == 0) {
			continue ;
		}
		const auto unchanged = current.size() - count * rule.from.size() ; // 置換範囲外のbyte数
		// 加算と乗算より前に本文上限を検証する
		if( unchanged > K_MAXIMUM_TEXT_BYTES || count > (K_MAXIMUM_TEXT_BYTES - unchanged) / rule.to.size()) {
			throw OperationError( ErrorKind::RESULT_TOO_LARGE) ;
		}
		std::string replaced ; // 各一致を原文順に連結する一時本文
		replaced.reserve( unchanged + count * rule.to.size()) ;
		std::size_t start = 0 ; // 直前の一致の終端byte
		auto		position = current.find( rule.from) ; // 現在の一致の先頭byte
		// 元本文の各一致を一度だけ置換する
		while( position != std::string::npos) {
			replaced.append( current, start, position - start) ;
			replaced += rule.to ;
			start = position + rule.from.size() ;
			position = current.find( rule.from, start) ;
		}
		replaced.append( current, start) ;
		current.swap( replaced) ;
	}
	return current ;
}

//------------------------------------------------------------------------------
/**
 * @brief 既存規則を適用した原文で最終規則の一致数と全体の出力量を検証します
 * @param[in] source 呼出し中に借用する時刻・話者付きの不変の認識結果
 * @param[in] rules 呼出し中に借用する、件数を数える最終規則を含む検証済み規則
 * @return 最終規則の発言ごとの非重複一致数。規則が空または一致がなければ0
 * @throws OperationError 規則数が32件を超えるか、置換後のUTF-8本文合計が8MiBを超える場合
 */
//------------------------------------------------------------------------------
std::size_t countTranscriptReplacement( const Transcript &source, const std::span<const TranscriptReplacement> rules)
{
	// 初回置換前には件数がなく、規則がなければ全行を読み直さない
	if( rules.empty()) {
		return 0 ;
	}
	// 履歴と同じ規則数上限で処理量を抑える
	if( rules.size() > K_MAXIMUM_TRANSCRIPT_REPLACEMENTS) {
		throw OperationError( ErrorKind::RESULT_TOO_LARGE) ;
	}
	std::size_t bytesRemaining = K_MAXIMUM_TEXT_BYTES ; // 全置換後の本文に使えるbyte残量
	std::size_t count = 0 ; // 今回の規則で一致した箇所の合計
	const auto &rule = rules.back() ; // 確定前に件数を示す新しい規則
	// 発言ごとに一致を探し、全文の置換後容量も合計する
	for( const auto &line : source.lines) {
		const auto text = applyTranscriptReplacements( line.text, rules.first( rules.size() - 1)) ; // 置換前の表示本文
		const auto matches = countMatches( text, rule.from) ; // 当行の非重複一致数
		const auto unchanged = text.size() - matches * rule.from.size() ; // 当行に残る既存byte数
		// 一部だけ確定させず、全文が収まらない操作を拒否する
		if( unchanged > bytesRemaining || matches > (bytesRemaining - unchanged) / rule.to.size()) {
			throw OperationError( ErrorKind::RESULT_TOO_LARGE) ;
		}
		bytesRemaining -= unchanged + matches * rule.to.size() ;
		count += matches ;
	}
	return count ;
}

} // namespace koefude
