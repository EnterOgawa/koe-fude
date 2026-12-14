//------------------------------------------------------------------------------
/**
 * Copyright (c) 2026 Shunji Ogawa.
 * SPDX-License-Identifier: MIT
 *
 * @file gemini_audio_wire.cpp
 * @brief Gemini Transcribeの音声要求を組み立て、原文と単語時刻を検証します
 * @version 1.3.0
 * @date 2026/12/14
 * @author Shunji Ogawa
 *
 * @par 更新履歴
 * <pre>
 * VerNo. author        update      comment
 * 1.3.0  Shunji Ogawa  2026/12/14  新規作成
 * 1.3.0  Shunji Ogawa  2026/12/14  ADR1473の話者要求と検証済みの語別話者を追加
 * 1.3.0 Shunji Ogawa 2026/12/14 関数の契約と分岐の説明を規約に合わせて整備
 * </pre>
 */
//------------------------------------------------------------------------------
#include "core/gemini_audio_wire.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <windows.h>
#include <wincrypt.h>
#include <json.hpp>

#include "core/api_audio_transcription.h"
#include "core/api_text_correction.h"
#include "core/types.h"

namespace koefude {
namespace {

using Json = nlohmann::json ; // 既存の固定版JSON parser
constexpr std::uint64_t K_NS_PER_SECOND = 1'000'000'000 ; // RESTの小数9桁までを整数で検証
constexpr std::uint64_t K_NS_PER_MS = 1'000'000 ; // TextTokenのmsへの換算

/** @brief 窓内で前後の語と照合するまで時刻を丸めずに保持する一語です */
struct GeminiWord {
	/// 窓始端からの開始ns。終了nsが0のときは未確定
	std::uint64_t startNs = 0 ;
	/// 窓始端からの終了ns。時刻の欠落・不正は0
	std::uint64_t endNs = 0 ;
	/// 連結したUTF-8原文での開始byte
	std::size_t	  textBegin = 0 ;
	/// 連結したUTF-8原文での終端byte。後続の区切りは含めません
	std::size_t	  textEnd = 0 ;
	/// Googleの窓内話者番号。未要求・不明・競合は-1
	int			  speaker = -1 ;
	/// 当該text内の両端のbyte位置を応答が明示した場合だけtrue
	bool		  indexed = false ;
} ;

//------------------------------------------------------------------------------
/**
 * @brief 不正な音声や応答を自由文のない検証エラーとして拒否します
 * @throws OperationError INVALID_INPUTとERROR_INVALID_DATAで処理を打ち切ります
 */
//------------------------------------------------------------------------------
[[noreturn]] void invalid()
{
	throw OperationError( ErrorKind::INVALID_INPUT, ERROR_INVALID_DATA) ;
}

//------------------------------------------------------------------------------
/**
 * @brief Windows x64のlittle endian順でWAVの整数欄を読みます
 * @param[in] wav 44byte以上と確認済みの最小WAVを同期借用します
 * @param[in] offset 固定header内に全4byteが収まる欄の開始位置（byte）
 * @return 整列を仮定せず読み取った32bit符号なし整数
 */
//------------------------------------------------------------------------------
[[nodiscard]] std::uint32_t wavField( std::string_view wav, std::size_t offset) noexcept
{
	std::uint32_t field = 0 ; // header内のlittle endian整数
	std::memcpy( &field, wav.data() + offset, sizeof(field)) ;
	return field ;
}

//------------------------------------------------------------------------------
/**
 * @brief 応答の全fieldを容量・深さ・イベント数で制限し、重複keyと後続データを拒否します
 * @param[in] body 呼出し中だけ借用するUTF-8のHTTP本文
 * @return 全fieldを検証した所有JSON
 * @throws OperationError 入力長・深さ・イベント数の上限違反、NULまたは重複key
 * @throws nlohmann::json::parse_error UTF-8またはJSON構文が不正な場合
 */
//------------------------------------------------------------------------------
[[nodiscard]] Json readResponse( std::string_view body)
{
	// parserが終端と解釈する生NULや上限超過を構文解析の前に拒否します
	if( body.empty() || body.size() > K_GEMINI_AUDIO_RESPONSE_LIMIT || body.find( '\0') != std::string_view::npos) {
		invalid() ;
	}

	std::vector<std::set<std::string>> keys ; // 現在開いている各objectのkey集合
	std::size_t						   events = 0 ; // 未知fieldも含めた解析量
	const auto						   check =
		//------------------------------------------------------------------------------
		/**
		 * @brief JSONの入れ子と重複keyをobjectの確定前に検証します
		 * @param[in] depth 現在の入れ子の深さ
		 * @param[in] event parserが通知する構文要素の種別
		 * @param[in] value 通知中だけ借用する解析中の要素。keyの文字列だけを利用します
		 * @return 正常な要素を保持するためtrue。制限超過や重複時は例外で解析を止めます
		 */
		//------------------------------------------------------------------------------
		[&]( int depth, Json::parse_event_t event, const Json &value)
		{
			// 10分の単語注釈を収め、巨大な未知配列や深い入れ子を制限します
			if( depth > 16 || ++events > 250'000) {
				invalid() ;
			}
			// 兄弟objectの同名keyは互いに独立に扱います
			if( event == Json::parse_event_t::object_start) {
				keys.emplace_back() ;
			}
			// escape展開後の同名keyによる先行内容の上書きを拒否します
			if( event == Json::parse_event_t::key) {
				std::string name ; // 当該object内で照合するUTF-8のkey
				value.get_to( name) ;
				// 重複を発見した時点で応答全体を無効にします
				if( !keys.back().insert( std::move( name)).second) {
					invalid() ;
				}
			}
			// object終端でこの階層の集合だけを解放します
			if( event == Json::parse_event_t::object_end) {
				keys.pop_back() ;
			}
			return true ;
		} ;
	return Json::parse( body, check) ;
}

//------------------------------------------------------------------------------
/**
 * @brief 秒単位の非負のREST Durationを小数9桁まで整数演算で読みます
 * @param[in] word 同期借用するword_info注釈
 * @param[in] field 開始または終了の借用key。NULL不可、NUL終端
 * @return 窓始端基準のns。省略・不正形式・整数部4桁以上は空です
 */
//------------------------------------------------------------------------------
[[nodiscard]] std::optional<std::uint64_t> offsetNs( const Json &word, const char *field)
{
	const auto it = word.find( field) ; // RESTでは単位s付きの文字列
	// 欠落を時刻0に読み替えません
	if( it == word.end() || !it->is_string()) {
		return std::nullopt ;
	}
	std::string raw ; // 単位を含む元の文字列
	it->get_to( raw) ;
	// 窓長の照合に使う秒表記の最大長に限り、末尾の単位sを要求する
	if( raw.size() > 14 || !raw.ends_with( 's')) {
		return std::nullopt ;
	}
	std::string_view digits = raw ; // 末尾の単位を除く数値部分
	digits.remove_suffix( 1) ;
	const auto dot = digits.find( '.') ; // 小数点は任意
	const auto seconds = digits.substr( 0, dot) ; // 秒の整数部
	const auto fraction = dot == digits.npos ? std::string_view{} : digits.substr( dot + 1) ; // 小数部
	// 指数・符号・空の小数部・余分な文字を拒否し、以後の算術範囲を固定します
	if( seconds.empty() || seconds.size() > 3 || seconds.find_first_not_of( "0123456789") != digits.npos ||
	   (dot != digits.npos && fraction.empty()) || fraction.size() > 9 ||
	   fraction.find_first_not_of( "0123456789") != digits.npos) {
		return std::nullopt ;
	}
	std::uint64_t nanos = 0 ; // 最大999秒台を表現できる整数
	// 整数部の全桁を十進数として取り込みます
	for( const char digit : seconds) {
		nanos = nanos * 10 + static_cast<unsigned>( digit - '0') ;
	}
	// 小数部を右側だけゼロ埋めして9桁のnsに揃えます
	for( std::size_t i = 0; i < 9; ++i) {
		nanos = nanos * 10 + (i < fraction.size() ? static_cast<unsigned>( fraction[i] - '0') : 0U) ;
	}
	return nanos ;
}

//------------------------------------------------------------------------------
/**
 * @brief 語として時刻が付かないことのある空白・句読点だけを読み飛ばします
 * @param[in] text 読み取り中だけ借用するUTF-8の原文
 * @param[in] cursor 対応確認済みの原文終端byte。本文長以内の文字境界です
 * @return 次の本文文字の開始byte。残りが区切りだけなら本文長です
 */
//------------------------------------------------------------------------------
[[nodiscard]] std::size_t skipSeparators( std::string_view text, std::size_t cursor) noexcept
{
	constexpr std::string_view K_ASCII = " \t\r\n.,!?:;\"()" ; // 半角空白と約物
	constexpr std::string_view K_WIDE = "　、。！？：；，．「」『』（）【】…“”" ; // 各3byteの区切り
	// 語や数字を跨がず、明示した区切りだけを原順に消費します
	while( cursor < text.size()) {
		// 半角の区切りは1byteずつ進めます
		if( K_ASCII.find( text[cursor]) != K_ASCII.npos) {
			++cursor ;
			continue ;
		}
		// 同じ3byteの約物でなければ本文文字なので照合へ戻ります
		if( text.size() - cursor < 3 || K_WIDE.find( text.substr( cursor, 3)) == K_WIDE.npos) {
			break ;
		}
		cursor += 3 ;
	}
	return cursor ;
}

//------------------------------------------------------------------------------
/**
 * @brief 原文との逐次照合で確定したUTF-8 byte位置を任意の注釈indexと照合します
 * @param[in] word 同期借用するword_info注釈
 * @param[in] field 半開範囲の開始または終了を示す借用key。NULL不可、NUL終端
 * @param[in] expected 当該text先頭基準で照合したbyte位置
 * @return 省略または非負整数として完全一致した場合だけtrue
 */
//------------------------------------------------------------------------------
[[nodiscard]] bool indexMatches( const Json &word, const char *field, std::size_t expected)
{
	const auto index = word.find( field) ; // indexは文字数に換算しません
	return index == word.end() || (index->is_number_unsigned() && *index == expected) ;
}

//------------------------------------------------------------------------------
/**
 * @brief 話者ラベルから当該リクエスト内だけで有効な話者番号を読み取ります
 * @param[in] word 呼出し中だけ借用するword_info注釈
 * @return spk:0からspk:7に完全一致した場合の0から7。欠落・未知の形式は-1
 */
//------------------------------------------------------------------------------
[[nodiscard]] int speakerNumber( const Json &word)
{
	const auto value = word.find( "speaker") ; // 数値や表示名はラベルとして扱いません
	// 話者を通知しない語へ前後の番号を引き継ぎません
	if( value == word.end() || !value->is_string()) {
		return -1 ;
	}
	const std::string_view label = value->get_ref<const std::string &>() ; // 検証時だけ借用する応答文字列
	// 接頭辞・桁数・上限を限定し、応答中の自由文を保持しません
	if( label.size() != 5 || !label.starts_with( "spk:") || label[4] < '0' || label[4] > '7') {
		return -1 ;
	}
	return label[4] - '0' ;
}

//------------------------------------------------------------------------------
/**
 * @brief 一つのtextの語を原文順に照合し、本文の対応と時刻の欠落を独立に検証します
 * @param[in] part 呼出し中だけ借用するモデル出力のtext要素
 * @param[in] text 同要素のUTF-8本文。呼出し中だけ借用します
 * @param[in] textOffset 窓の連結原文で当該textが始まるbyte位置
 * @param[in] windowNs 実際に送信した窓の長さ（ns）
 * @param[in] speakerDiarization Googleの話者分離を要求した場合だけtrue
 * @param[in,out] words 窓内の語列。falseでも本文位置の確かな話者を競合検査用に追記することがあります
 * @return 全文と全語の時刻が対応すればtrue。空白・約物だけなら注釈なしでもtrue
 */
//------------------------------------------------------------------------------
[[nodiscard]] bool appendWords( const Json &part, std::string_view text, std::size_t textOffset, std::uint64_t windowNs,
							   bool speakerDiarization, std::vector<GeminiWord> &words)
{
	const auto annotations = part.find( "annotations") ; // 語注釈がない場合も本文は保持します
	// 語注釈のない非空の発話内容へ別の語の時刻を当てません
	if( annotations == part.end() || !annotations->is_array()) {
		return skipSeparators( text, 0) == text.size() ;
	}
	const auto	first = words.size() ; // このtextで追加する語列の開始位置
	std::size_t cursor = 0 ; // このtextで次に照合するbyte位置
	bool		matched = true ; // 原文全体と逐次照合できる間だけindex省略を許します
	bool		timed = true ; // 時刻が欠けても語の表記は次の語の位置照合に使います
	// 全注釈を原順で処理し、未対応部分をまたいで同じ表記を検索しません
	for( const auto &word : *annotations) {
		// 種別不明の要素があるときは省略された語位置を確定しません
		if( !word.is_object() || !word.contains( "type") || !word.at( "type").is_string()) {
			matched = false ;
			continue ;
		}
		// 語以外の付加情報を時刻として使いません
		if( word.at( "type") != "word_info") {
			continue ;
		}
		// 語数の上限を超えた窓ではこれ以上位置を確定しません
		if( words.size() >= K_MAXIMUM_ASR_TOKENS) {
			return false ;
		}
		// 空の語や本文のない注釈を話者区間に読み替えません
		if( !word.contains( "text") || !word.at( "text").is_string() ||
		   word.at( "text").get_ref<const std::string &>().empty()) {
			matched = false ;
			continue ;
		}
		const std::string_view spelling = word.at( "text").get_ref<const std::string &>() ; // 原文との照合用
		const bool			   indexed = word.contains( "start_index") && word.contains( "end_index") ; // 両端の明示
		// 全文照合では語のない句読点と空白だけを読み飛ばします
		if( matched && !text.substr( cursor).starts_with( spelling)) {
			cursor = skipSeparators( text, cursor) ;
		}
		// 原文が一部欠けるときは両indexと実際のUTF-8表記の完全一致を求めます
		if( !matched || !text.substr( cursor).starts_with( spelling) || !indexMatches( word, "start_index", cursor) ||
		   !indexMatches( word, "end_index", cursor + spelling.size())) {
			matched = false ;
			// 整数型と上限を確認してから本文の開始byteとして使います
			if( !indexed || !word.at( "start_index").is_number_unsigned() ||
			   word.at( "start_index").get<std::uint64_t>() > text.size()) {
				continue ;
			}
			cursor = word.at( "start_index").get<std::size_t>() ;
			// 検証済みUTF-8の語との完全一致により文字途中の切断も拒否します
			if( !text.substr( cursor).starts_with( spelling) ||
			   !indexMatches( word, "end_index", cursor + spelling.size())) {
				continue ;
			}
		}
		GeminiWord match ; // 語と一致した実byte範囲に隣の句読点を含めません
		match.textBegin = textOffset + cursor ;
		cursor += spelling.size() ;
		match.textEnd = textOffset + cursor ;
		match.indexed = indexed ;
		const auto start = offsetNs( word, "start_offset") ; // 窓始端からの開始ns
		const auto end = offsetNs( word, "end_offset") ; // 窓始端からの終了ns
		// 窓外・時刻欠落・msで長さを表せない語は位置だけを重複検査に使います
		if( !start || !end || *end > windowNs || *start / K_NS_PER_MS >= *end / K_NS_PER_MS) {
			timed = false ;
		} else {
			match.startNs = *start ;
			match.endNs = *end ;
			match.speaker = speakerDiarization ? speakerNumber( word) : -1 ;
		}
		words.push_back( match) ;
	}
	// 繰り返し語の位置が曖昧な部分対応では、先頭側の語にも両端の明示を求めます
	if( !matched || skipSeparators( text, cursor) != text.size()) {
		// この要素で追加した全語から暗黙の位置に依存する話者だけを外します
		for( auto i = first; i < words.size(); ++i) {
			// 同じ表記が複数あり得るので先頭の一致をそのまま採用しません
			if( !words[i].indexed) {
				words[i].speaker = -1 ;
			}
		}
		return false ;
	}
	return timed ;
}

//------------------------------------------------------------------------------
/**
 * @brief 窓全体で前後の語の時刻と本文位置を検査し、重複や逆順に関係する両側の話者を除きます
 * @param[in,out] words 原文順の検証用語列。後続語と競合する話者を未確定へ変更します
 * @param[in] windowNs 実送信した窓の長さ（ns）
 * @param[in] aligned 全要素で全語の本文と時刻を照合できた場合にtrue
 * @param[in,out] result 連結済み原文を持つ結果。本文を保持し、全語対応時のtokensと確定したspeakerTokensを格納します
 */
//------------------------------------------------------------------------------
void finishWords( std::vector<GeminiWord> &words, std::uint64_t windowNs, bool aligned, ApiAudioChunkResult &result)
{
	std::uint64_t nextStartNs = windowNs ; // 後続語で最も早い開始ns
	std::size_t	  nextBegin = result.text.size() ; // 後続語で最も手前の開始byte
	// 末尾から全語を走査し、後続語と競合する先行語を先着順で採用しないようにします
	for( auto it = words.rbegin(); it != words.rend(); ++it) {
		// nsの段階で比較し、msへの丸めで微小な重複を隠しません
		if( it->endNs > nextStartNs || it->textEnd > nextBegin) {
			it->speaker = -1 ;
			aligned = false ;
		}
		// 時刻欠落を開始0と解釈すると、先行語の正常な時刻まで取り消してしまいます
		if( it->endNs != 0) {
			nextStartNs = std::min( nextStartNs, it->startNs) ;
		}
		nextBegin = std::min( nextBegin, it->textBegin) ;
	}
	std::uint64_t lastEndNs = 0 ; // 先行語で最も遅い終了ns
	std::size_t	  lastEnd = 0 ; // 先行語で最も後ろの終端byte
	// 原順で全語を再確認し、先行語とも競合しない話者だけを確定します
	for( const auto &word : words) {
		const auto startMs = static_cast<std::int64_t>( word.startNs / K_NS_PER_MS) ; // 窓内開始ms
		const auto endMs = static_cast<std::int64_t>( word.endNs / K_NS_PER_MS) ; // 窓内終了ms
		// 対応不明の本文や語間の区切りを話者範囲に加えません
		if( word.speaker >= 0 && word.startNs >= lastEndNs && word.textBegin >= lastEnd) {
			result.speakerTokens.push_back( {startMs, endMs, word.textBegin, word.textEnd, word.speaker}) ;
		}
		lastEndNs = std::max( lastEndNs, word.endNs) ;
		lastEnd = std::max( lastEnd, word.textEnd) ;
		// 従来の語列は全語が対応した窓だけで先頭から末尾まで原文を被覆します
		if( aligned) {
			// 語間の区切りは従来どおり直前の語に含めます
			if( !result.tokens.empty()) {
				result.tokens.back().textEnd = word.textBegin ;
			}
			result.tokens.push_back( {startMs, endMs, result.text.size()}) ;
		}
	}
}

//------------------------------------------------------------------------------
/**
 * @brief 完了済みのモデル出力だけを読み、原文の順序・改行と窓内の語位置を保持します
 * @param[in] root 同期借用する検証済みJSON
 * @param[in] sentSamples 一窓の実送信sample数。16kHzで600秒以下です
 * @param[in] speakerDiarization Googleの話者分離を要求した場合だけtrue
 * @return 所有する完了本文と全対応時の語列、検証済みの語別話者。未完了や本文不正は例外で拒否します
 */
//------------------------------------------------------------------------------
[[nodiscard]] ApiAudioChunkResult readTranscript( const Json &root, std::uint64_t sentSamples, bool speakerDiarization)
{
	// 未完了・エラーを伴う応答を再開可能な完全prefixへ含めません
	if( root.at( "status") != "completed" || (root.contains( "error") && !root.at( "error").is_null()) ||
	   !root.at( "steps").is_array()) {
		invalid() ;
	}
	ApiAudioChunkResult		result ; // 検証完了まで呼出し側から見えない一窓
	const auto				windowNs = sentSamples * K_NS_PER_SECOND / K_SAMPLE_RATE ; // 最大600秒の実送信長
	std::vector<GeminiWord> words ; // text要素を跨いで時刻と語順を検証する有界な語列
	bool					foundText = false ; // 明示された空文字列と本文欠落の区別
	bool					aligned = true ; // 従来の語列に必要な全文の対応
	// 入力や中間処理を本文へ混ぜず、全モデル出力の順序を保持します
	for( const auto &step : root.at( "steps")) {
		// 出力かどうかを識別できない不正な要素を読み飛ばしません
		if( !step.at( "type").is_string()) {
			invalid() ;
		}
		// 入力の再掲を文字起こしとして取り込みません
		if( step.at( "type") != "model_output") {
			continue ;
		}
		const auto &content = step.at( "content") ; // 一つの出力に属する全要素
		// 空配列を空の認識本文へ読み替えません
		if( !content.is_array() || content.empty()) {
			invalid() ;
		}
		// 複数のtextを区切りの挿入や削除なしで連結します
		for( const auto &part : content) {
			// 文字起こし用のtext以外を一部だけ除いて成功にしません
			if( part.at( "type") != "text" || !part.at( "text").is_string()) {
				invalid() ;
			}
			std::string text ; // この要素の原文を検証後にそのまま採用します
			part.at( "text").get_to( text) ;
			// 上限は要素ごとでなく一窓の原文全体で守ります
			if( text.size() > K_API_AUDIO_TEXT_LIMIT - result.text.size() || text.find( '\0') != text.npos) {
				invalid() ;
			}
			// 先行要素の語時刻がなくても、後続要素で独立に検証できる話者は保持します
			if( aligned || speakerDiarization) {
				aligned = appendWords( part, text, result.text.size(), windowNs, speakerDiarization, words) && aligned ;
			}
			result.text += text ;
			foundText = true ;
		}
	}
	// 本文が一つもない完了応答を無音とみなしません
	if( !foundText) {
		invalid() ;
	}
	finishWords( words, windowNs, aligned, result) ;
	// 応答が通知したモデルだけを固定IDと照合し、未知の通知を区別する
	if( root.contains( "model")) {
		result.modelReport = root.at( "model") == std::string( K_GEMINI_AUDIO_MODEL) ? ApiAudioModelReport::VERIFIED
																				   : ApiAudioModelReport::UNVERIFIED ;
	}
	result.complete = true ;
	result.billing = ApiTextBilling::USAGE_MISSING ;
	return result ;
}

} // namespace

//------------------------------------------------------------------------------
/**
 * @brief 日本語の逐語本文と語時刻を求める保存無効の同期Interactions要求を作ります
 * @param[in] wav 呼出し中だけ借用する16kHz mono PCM16の最小WAV。一窓1sampleから600秒まで
 * @param[in] speakerDiarization trueの場合だけ同じ窓にGoogleの話者分離を要求します
 * @return 認証やファイル情報を含まない所有UTF-8 JSON。送信は行いません
 * @throws OperationError WAVの形式・長さが不正な場合、またはBase64変換が失敗した場合
 */
//------------------------------------------------------------------------------
std::string makeGeminiAudioBody( std::string_view wav, bool speakerDiarization)
{
	// 既存の最小WAVだけを受け付け、追加metadata・不正長・別の音声形式を送信しません
	if( wav.size() < 46 || wav.size() > 44 + 2 * K_API_AUDIO_WINDOW_SAMPLES || wav.size() % 2 != 0 ||
	   !wav.starts_with( "RIFF") || wavField( wav, 4) != wav.size() - 8 || wav.substr( 8, 8) != "WAVEfmt " ||
	   wavField( wav, 16) != 16 || wavField( wav, 20) != 0x00010001 || wavField( wav, 24) != K_SAMPLE_RATE ||
	   wavField( wav, 28) != K_SAMPLE_RATE * 2 || wavField( wav, 32) != 0x00100002 || wav.substr( 36, 4) != "data" ||
	   wavField( wav, 40) != wav.size() - 44) {
		invalid() ;
	}

	constexpr std::string_view K_PREFIX = R"({"model":")" ; // 登録済みの固定モデル
	// 保存無効の一窓。Base64はdata文字列の内側にだけ出力します
	constexpr std::string_view K_INPUT = R"(","store":false,"input":[{"type":"audio","mime_type":"audio/wav","data":")" ;
	// 日本語と逐語を固定し、話者分離の有無だけを保存済みの送信条件に合わせます
	constexpr std::string_view K_MODE =
		R"("}],"generation_config":{"transcription_config":{"language_codes":["ja-JP"],)"
		R"("mode":{"type":"verbatim",)" ;
	const std::string_view	   speaker = speakerDiarization ? R"("diarization_mode":"speaker",)" : "" ; // 窓内話者
	constexpr std::string_view K_SUFFIX = R"("timestamp_granularities":["word"]}}}})" ; // 全窓で語時刻を要求
	const auto				   encoded = (wav.size() + 2) / 3 * 4 ; // 改行なしBase64の文字数
	// 事前確保する要求全体のbyte数
	const auto size = K_PREFIX.size() + K_GEMINI_AUDIO_MODEL.size() + K_INPUT.size() + encoded + K_MODE.size() +
					  speaker.size() + K_SUFFIX.size() ;
	// 最大窓でも構造を含めた予算内に限りDWORDへ変換します
	if( size > K_GEMINI_AUDIO_BODY_LIMIT) {
		invalid() ;
	}

	std::string body ; // 大きなBase64文字列を中間JSONに複製せず最終本文へ直接書き込みます
	body.reserve( size) ;
	body += K_PREFIX ;
	body += K_GEMINI_AUDIO_MODEL ;
	body += K_INPUT ;
	const auto offset = body.size() ; // 書き込むBase64文字列の先頭byte
	DWORD	   length = static_cast<DWORD>( encoded + 1) ; // Win32の終端NULを含む出力容量
	body.resize( offset + length) ;
	// 同期Win32呼出し中だけ借用WAVをBYTE列として渡し、終端を除く実出力長を確認します
	if( !CryptBinaryToStringA( reinterpret_cast<const BYTE *>( wav.data()), static_cast<DWORD>( wav.size()),
							 CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, body.data() + offset, &length) ||
	   length != encoded) {
		invalid() ;
	}
	body.resize( offset + encoded) ;
	body += K_MODE ;
	body += speaker ;
	body += K_SUFFIX ;
	return body ;
}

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
ApiAudioChunkResult parseGeminiAudioResponse( const ApiAudioHttpResponse &response, std::uint64_t sentSamples,
											 bool speakerDiarization)
{
	ApiAudioChunkResult failure ; // 部分本文・エラー自由文・応答IDは残しません
	failure.http = response.status ;
	failure.code = response.error ;
	failure.billing = response.attempted ? ApiTextBilling::OUTCOME_UNKNOWN : ApiTextBilling::NOT_SENT ;
	// 取消し・通信失敗・HTTPエラーでは応答を読み取らず元の診断を保ちます
	if( response.error || response.status < 200 || response.status >= 300) {
		return failure ;
	}
	try {
		// 未送信や不正長を完了扱いせず、以後のns換算を600秒以内に限ります
		if( !response.attempted || !sentSamples || sentSamples > K_API_AUDIO_WINDOW_SAMPLES) {
			invalid() ;
		}
		auto result = readTranscript( readResponse( response.body), sentSamples, speakerDiarization) ; // 検証済みの一窓
		result.http = response.status ;
		return result ;
	} catch( ...) {
		failure.code = ERROR_INVALID_DATA ;
		return failure ;
	}
}

//------------------------------------------------------------------------------
/**
 * @brief Geminiの逐次照合で許す空白と約物だけの範囲かを確認します
 * @param[in] text 表示に使うUTF-8本文の借用範囲
 * @return 範囲全体が空または区切りならtrue、それ以外はfalse
 */
//------------------------------------------------------------------------------
bool isGeminiTextSeparator( std::string_view text) noexcept
{
	return skipSeparators( text, 0) == text.size() ;
}
} // namespace koefude
