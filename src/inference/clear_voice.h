//------------------------------------------------------------------------------
/**
 * Copyright (c) 2026 Shunji Ogawa.
 * SPDX-License-Identifier: MIT
 *
 * @file clear_voice.h
 * @brief ローカル文字起こし用のクリアボイスを宣言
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
#pragma once

#include "core/types.h"

namespace koefude {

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
[[nodiscard]] AudioData clearVoiceAudio( const AudioData &audio, std::stop_token stop, const ProgressCallback &progress) ;

} // namespace koefude
