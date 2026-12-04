//------------------------------------------------------------------------------
/**
 * Copyright (c) 2026 Shunji Ogawa.
 * SPDX-License-Identifier: MIT
 *
 * @file overlap_review.h
 * @brief 同時発話の試用結果を生成する同期処理を宣言
 * @version 1.2.0
 * @date 2026/12/03
 * @author Shunji Ogawa
 *
 * @par 更新履歴
 * <pre>
 * 1.2.0 Shunji Ogawa 2026/12/03 新規作成
 * 1.2.0 Shunji Ogawa 2026/12/04 ADR1466で録音内の任意の二人を扱う契約を記載
 * </pre>
 */
//------------------------------------------------------------------------------
#pragma once

#include "core/pipeline.h"

namespace koefude {

//------------------------------------------------------------------------------
/**
 * @brief 同時発話を含む短い窓を二波形へ分離し、確認用に再認識する
 * @param[in] audio 元の16 kHz mono PCM。同期呼出し中だけ借用
 * @param[in] options 元認識の固定設定とローカルの試用モデル領域
 * @param[in] turns 録音全体のraw話者区間。初出番号と第三者の活動を照合するため同期中だけ借用
 * @param[in] lines 通常の話者付き行と同時発話の根拠を持つ時刻順の本文
 * @param[in] stop 実効取消しtoken
 * @param[in] progress 任意の同期進捗通知
 * @return 通常本文と独立した有界の確認結果
 * @throws OperationError モデル不正、推論失敗、取消し
 */
//------------------------------------------------------------------------------
[[nodiscard]] OverlapReview reviewOverlappingSpeech( const AudioData &audio, const EngineOptions &options,
													std::span<const SpeakerTurn>	turns,
													std::span<const TranscriptLine> lines, std::stop_token stop,
													const ProgressCallback &progress) ;

} // namespace koefude
