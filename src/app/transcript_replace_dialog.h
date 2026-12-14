//------------------------------------------------------------------------------
/**
 * Copyright (c) 2026 Shunji Ogawa.
 * SPDX-License-Identifier: MIT
 *
 * @file transcript_replace_dialog.h
 * @brief 原文置換の入力と件数確認を行います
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

#include "app/resource.h"
#include "app/localization.h"
#include "core/transcript_replace.h"
#include "platform/win_helpers.h"

#include <array>
#include <memory>
#include <string>
#include <utility>
#include <windows.h>

namespace koefude {

/** @brief 原文置換ダイアログを開いている間の所有状態です */
struct TranscriptReplacementDialog {
	/// 件数計算に使う不変の認識結果
	std::shared_ptr<const Transcript> source ;
	/// 確定後にだけカードへ渡す規則
	TranscriptReplacements			  rules ;
} ;

//------------------------------------------------------------------------------
/**
 * @brief 完了済み原文の文字置換と直前の置換の取消しを受け付けます
 * @param[in] window このダイアログの通知中に有効なHWND
 * @param[in] message Win32通知種別
 * @param[in] wparam WM_INITDIALOGでは初期focus候補HWND、WM_COMMANDでは下位wordが操作ID
 * @param[in] lparam WM_INITDIALOGで非nullの編集状態を渡します。DWLP_USERの借用はmodal終了まで有効
 * @return 処理済みはTRUE、未処理はFALSE。初期化時のTRUEは既定の初期focusを許可します
 * @note EndDialogの結果は置換・取消しを承認した場合IDOK、閉じる場合IDCANCEL、例外時IDABORT
 * 履歴の適用と保存は呼出し元が行います
 */
//------------------------------------------------------------------------------
inline INT_PTR CALLBACK transcriptReplacementProc( HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept
{
	auto *state =
		reinterpret_cast<TranscriptReplacementDialog *>( GetWindowLongPtrW( window, DWLP_USER)) ; // 同期modal中の借用
	try {
		// 入力欄と操作可否を初期化する
		if( message == WM_INITDIALOG) {
			state = reinterpret_cast<TranscriptReplacementDialog *>( lparam) ;
			SetWindowLongPtrW( window, DWLP_USER, reinterpret_cast<LONG_PTR>( state)) ;
			EnableWindow( GetDlgItem( window, IDC_TRANSCRIPT_REPLACE_UNDO), !state->rules.empty()) ;
			EnableWindow( GetDlgItem( window, IDOK), state->rules.size() < K_MAXIMUM_TRANSCRIPT_REPLACEMENTS) ;
			// UTF-8確定時の上限とは別に各入力欄のUTF-16 code unit数を制限する
			for( const int id : {IDC_TRANSCRIPT_REPLACE_FROM, IDC_TRANSCRIPT_REPLACE_TO}) {
				SendDlgItemMessageW( window, id, EM_SETLIMITTEXT, K_MAXIMUM_REPLACEMENT_BYTES, 0) ;
			}
			return TRUE ;
		}
		// Escapeや閉じる操作は編集中の規則だけを破棄する
		if( message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wparam) == IDCANCEL)) {
			EndDialog( window, IDCANCEL) ;
			return TRUE ;
		}
		// 編集状態がない通知とWM_COMMAND以外は既定処理へ委ねる
		if( message != WM_COMMAND || !state) {
			return FALSE ;
		}
		const auto command = LOWORD(wparam) ; // 現在のダイアログのcontrol ID
		const auto title = resource( IDS_TRANSCRIPT_REPLACE_MENU) ; // 確認と検証案内の共通表題
		// 最後の規則を除いてその前の本文を復元する
		if( command == IDC_TRANSCRIPT_REPLACE_UNDO && !state->rules.empty()) {
			// 直前の置換を戻す明示確認後にだけ適用する
			if( MessageBoxW( window, resource( IDS_TRANSCRIPT_REPLACE_UNDO_CONFIRM).c_str(), title.c_str(),
						   MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
				state->rules.pop_back() ;
				EndDialog( window, IDOK) ;
			}
			return TRUE ;
		}
		// 上限時は取消しだけを受け付け、旧規則を保持する
		if( command != IDOK || state->rules.size() >= K_MAXIMUM_TRANSCRIPT_REPLACEMENTS) {
			return FALSE ;
		}
		std::array<wchar_t, K_MAXIMUM_REPLACEMENT_BYTES + 1> from{} ; // 検索文字列のUTF-16
		std::array<wchar_t, K_MAXIMUM_REPLACEMENT_BYTES + 1> to{} ; // 置換文字列のUTF-16
		GetDlgItemTextW( window, IDC_TRANSCRIPT_REPLACE_FROM, from.data(), static_cast<int>( from.size())) ;
		GetDlgItemTextW( window, IDC_TRANSCRIPT_REPLACE_TO, to.data(), static_cast<int>( to.size())) ;
		TranscriptReplacement rule{toUtf8( from.data()), toUtf8( to.data())} ; // 入力されたUTF-8の組
		// 文字列が正しくなければ入力を残して修正を促す
		if( !validTranscriptReplacement( rule)) {
			MessageBoxW( window, resource( IDS_TRANSCRIPT_REPLACE_INVALID).c_str(), title.c_str(),
						MB_OK | MB_ICONINFORMATION) ;
			return TRUE ;
		}
		auto proposed = state->rules ; // 件数確認中は元の規則を保持する
		proposed.push_back( std::move( rule)) ;
		const auto count = countTranscriptReplacement( *state->source, proposed) ; // 既存規則適用後の一致数
		// 一致しない場合は記録を増やさず再入力できるようにする
		if( count == 0) {
			MessageBoxW( window, resource( IDS_TRANSCRIPT_REPLACE_NO_MATCH).c_str(), title.c_str(),
						MB_OK | MB_ICONINFORMATION) ;
			return TRUE ;
		}
		const auto prompt = std::to_wstring( count) + resource( IDS_TRANSCRIPT_REPLACE_CONFIRM) ; // 本文を含まない確認
		// 件数を確認して承認した規則だけを確定する
		if( MessageBoxW( window, prompt.c_str(), title.c_str(), MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
			state->rules = std::move( proposed) ;
			EndDialog( window, IDOK) ;
		}
		return TRUE ;
	} catch( ...) {
		EndDialog( window, IDABORT) ; // Win32境界で失敗を呼出し元へ返す
		return TRUE ;
	}
}

} // namespace koefude
