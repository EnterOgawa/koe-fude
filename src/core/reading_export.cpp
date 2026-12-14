//------------------------------------------------------------------------------
/**
 * Copyright (c) 2026 Shunji Ogawa.
 * SPDX-License-Identifier: MIT
 *
 * @file reading_export.cpp
 * @brief 元行と時刻・話者を保持した整形TXTを構築します
 * @version 1.3.0
 * @date 2026/10/04
 * @author Shunji Ogawa
 * @par 更新履歴
 * <pre>
 * 0.1.0 Shunji Ogawa 2026/10/04 新規作成
 * 0.1.0 Shunji Ogawa 2026/10/04 所有snapshotから選択版を保存する境界を追加
 * 0.1.0 Shunji Ogawa 2026/11/10 ADR1372の独立話者投影と元原文保持を接続
 * 1.0.0 Shunji Ogawa 2026/11/11 ADR1408の指定見本書式・コメント配置へ移行
 * 1.0.0 Shunji Ogawa 2026/11/11 ADR1410の所有識別子・参照と宣言説明を規約へ整合
 * 1.0.0 Shunji Ogawa 2026/11/11 ADR1415の関数契約と参照を実宣言へ束縛
 * 1.0.0 Shunji Ogawa 2026/11/12 ADR1428の関数ヘッダーを上下区切り線と複数行へ統一
 * 1.0.0 Shunji Ogawa 2026/11/12 ADR1431の各関数へ役割・全引数・戻り値を直接記載
 * 1.0.0 Shunji Ogawa 2026/11/12 ADR1433の更新履歴を新規作成からの昇順・末尾追記へ統一
 * 1.0.0 Shunji Ogawa 2026/11/12 ADR1437のコメント行末・終端の句点を省略
 * 1.0.0 Shunji Ogawa 2026/11/17 ADR1447の任意録音開始時刻と連続話者見出しを接続
 * 1.1.0 Shunji Ogawa 2026/11/17 ADR1448の録音開始時刻対応版1.1.0へ版を整合
 * 1.2.0 Shunji Ogawa 2026/12/04 ADR1465の整形TXTから詳細推定区間を省略
 * 1.3.0 Shunji Ogawa 2026/12/14 ADR1474の原文の書き出しに利用者の文字置換を適用
 * </pre>
 */
//------------------------------------------------------------------------------
#include "core/reading_export.h"
#include "core/speaker_text_record.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace koefude {
namespace {
//------------------------------------------------------------------------------
/**
 * @brief 全文上限を加算前に守ります
 * @param[in,out] output 所有全文
 * @param[in] text 追加するUTF-8 borrow
 */
//------------------------------------------------------------------------------
void appendText( std::string &output, const std::string_view text)
{
	// 時刻・名前の増加も含めた既存の出力上限を守る
	if( text.size() > 4 * K_MAXIMUM_TEXT_BYTES - output.size()) {
		throw OperationError( ErrorKind::RESULT_TOO_LARGE) ;
	}
	output.append( text) ;
}
} // namespace

//------------------------------------------------------------------------------
/**
 * @brief 固定した版の全文をUTF-8へ構築します
 * @param[in] request 所有source/overlayを持つ保存要求。変更しません
 * @return 元offsetに基づく任意の時計付きTXT、または従来相対時刻の字幕
 * @throws OperationError 不整合なsource、未対応形式、容量超過
 * @note worker限定です。元音声・モデルを開きません
 * @see koefude::renderReadingExport
 */
//------------------------------------------------------------------------------
std::string renderReadingExport( const ExportJobRequest &request)
{
	// 空の結果や整形版でも不正な表示metadataを受理しない
	if( request.recordingStartMinutes && *request.recordingStartMinutes >= 1440) {
		throw OperationError( ErrorKind::INVALID_INPUT) ;
	}
	// 明示専用操作だけにlabelを出力し、通常raw/copy/字幕の契約を変えない
	if( request.speakerText) {
		// 明示話者出力は同sourceのTXTだけに限定する
		if( !request.source || !request.speakerAudio || request.format != ExportFormat::PLAIN_TEXT) {
			throw OperationError( ErrorKind::INVALID_INPUT) ;
		}
		return renderSpeakerTextExport( *request.source, *request.speakerAudio, *request.speakerText,
									   request.recordingStartMinutes) ;
	}
	// 不明な版と原文なしは出力先へ書き込む前に拒否する
	if( !request.source || static_cast<std::uint32_t>( request.display) > 1) {
		throw OperationError( ErrorKind::INVALID_INPUT) ;
	}
	// 原文TXTは任意の時計見出しを生成し、字幕は従来の相対cueを維持する
	if( request.display == ReadingDisplay::ORIGINAL) {
		// 字幕のescapeより前に本文だけを変え、発言時刻や話者名には触れない
		if( request.replacements && !request.replacements->empty()) {
			auto		copy = *request.source ; // 書き出しの間だけ所有する原文と同じ構造
			std::size_t bytesRemaining = K_MAXIMUM_TEXT_BYTES ; // 置換後の全本文に使えるbyte残量
			// 保存順を変えず、各発言だけに規則を適用する
			for( auto &line : copy.lines) {
				line.text = applyTranscriptReplacements( line.text, *request.replacements) ;
				// 全文が収まらなければ既存の出力先を書き換えない
				if( line.text.size() > bytesRemaining) {
					throw OperationError( ErrorKind::RESULT_TOO_LARGE) ;
				}
				bytesRemaining -= line.text.size() ;
			}
			return renderTranscript( copy, request.format, request.recordingStartMinutes) ;
		}
		return renderTranscript( *request.source, request.format, request.recordingStartMinutes) ;
	}
	// 補正語句の発話時刻を推定した字幕を作らない
	if( request.format != ExportFormat::PLAIN_TEXT) {
		throw OperationError( ErrorKind::INVALID_INPUT) ;
	}
	const auto	view = makeReadingView( request.source, request.sourceKey, request.formatted,
									   ReadingDisplay::FORMATTED) ; // 借用の寿命を持つ所有投影
	std::size_t changed = 0 ; // 変更を含む元行数
	std::size_t retained = 0 ; // 理由付きで原文を保持した行数
	// 全行の採用状態を本文と別の件数として示す
	for( const auto &line : view.lines()) {
		changed += line.kind == ReadingLineKind::REPLACED ? 1 : 0 ;
		retained += line.kind == ReadingLineKind::ORIGINAL_RETAINED ? 1 : 0 ;
	}
	std::string output = "整形文（時刻・話者は原文に基づく）\n変更行: " + std::to_string( changed) +
						 " / 原文保持行: " + std::to_string( retained) + "\n\n" ; // hashや内部profileは本文へ出さない
	// 既存投影のgroupを使い、別話者の行を跨いで本文を連結しない
	for( const auto &group : view.groups()) {
		const auto	  &first = view.lines()[group.lineIndices.front()] ; // 見出しに使う元話者の参照行
		TranscriptLine heading ; // 本文を複製せずgroup先頭時刻と話者だけを所有
		heading.startMs = group.startMs ;
		heading.endMs = group.endMs ;
		heading.speakers = first.original->speakers ;
		heading.attribution.kind = first.original->attribution.kind ;
		appendText( output, formatSpeechHeading( heading, view.source(), request.recordingStartMinutes) + "\n") ;
		// 元行順と各行の改行を保持して置換/原文を投影する
		for( const auto index : group.lineIndices) {
			appendText( output, view.lines()[index].text) ;
			appendText( output, "\n") ;
		}
		appendText( output, "\n") ;
	}
	return output ;
}

//------------------------------------------------------------------------------
/**
 * @brief 受付snapshotを既存atomic writerで保存します
 * @param[in] request 版・対象を固定した所有要求
 * @throws OperationError 出力不正/生成失敗/書込み失敗。既存出力を保持
 * @see koefude::saveReadingExport
 */
//------------------------------------------------------------------------------
void saveReadingExport( const ExportJobRequest &request)
{
	const auto contents = renderReadingExport( request) ; // 固定した受付版だけの全文
	saveRenderedTranscript( contents, request.output, request.format) ;
}
} // namespace koefude
