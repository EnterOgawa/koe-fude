# 音声・本文・通信と保存

原文の文字置換に入力した検索語と置換語を、履歴フォルダー内の `history.replacements-v1.bin` に保存します。置換内容は原文の表示と書き出しに使います。置換操作で外部に送信せず、診断ログにも記録しません。

1.1.0では、利用者が設定したファイル別の録音開始時刻も、現在ユーザー専用の履歴V9へ保存します。旧V1〜V8は開始時刻未設定として読み込みます。元音声の時刻offset・本文・API候補は変更せず、開始時刻の設定だけで通信や再認識は始まりません。設定した時計時刻は画面と明示保存するTXT・全文コピーに使い、音声API・文章改善APIの要求へ追加しません。


ADR1372のPC内話者表示は通常Parakeet Quality/CPUのtokenと保存済み全話者turnを使い、話者再解析と追加API送信はしません。
全PCM identity照合後に一contextで逐次処理し、原API byte/料金/文章改善を保持します。
検証用の有界native参照snapshotと原byte範囲を独立history.speaker-text-v1.binへ同writer/lockで保存します。
原音声/path/表示名は追加保存せず、snapshotの本文をlogへ出しません。削除時の派生cleanupも同writerです。
global op floorのmain metadata先行予約、source/plan/PCM/turn/prefix/方式と採取時asset pin、前採用/最新試行の分離を使います。
破損sidecarはraw閲覧を妨げず、通常保存で破損fileを無言上書きしません。明示行操作または新規適格APIの原文最終ACK後一回だけ起動します。
通常raw/TXT/字幕と比較右の改善文は保持し、曖昧/短い応答は中立、既存単一話者窓は全文を維持します。

2026/11/10 / Shunji Ogawa / 0.1.0 / MIT License

既定のParakeet/Whisper音声認識と話者処理はlocalです。準備済みモデルで起動から保存までofflineで使えます。
音声APIは、利用者が設定でプロバイダーを選択して適用した後の新規投入・再文字起こしと、同じ行の明示「音声APIの続きから再開」で使います。
音声APIを含む認識モデルの選択は、「適用」の保存成功後に次回起動にも復元します。キー登録・起動・履歴表示・既存行の再選択から音声送信を始めません。ローカル認識から音声APIへ自動で切り替えることもありません。

## 明示音声APIの送信

### Gemini Transcribe 1

「設定 → 文字起こし」でGemini Transcribe 1を選び、[Google AI Studio](https://aistudio.google.com/apikey)で発行したAPIキーを登録します。利用量と課金は、キーに紐づくGoogle Cloudプロジェクトに計上されます。

- キーを保存する場合は、現在のWindowsユーザーの資格情報にGoogle専用の登録先を使います。設定画面でキーを登録・削除するときの処理はPC内で完結します。
- 明示送信を承認した音声から、正規化済みWAVを最大10分ずつ `generativelanguage.googleapis.com/v1beta/interactions` に送ります。ファイル登録を使わず、応答を保存しない `store: false` で処理を要求します。
- クリアボイスをオンにした場合は、PCで処理した音声を送ります。再開に備え、元PCMと処理後PCMの照合値を履歴に保存します。処理済みPCMは一時領域に置き、処理の終了時に回収します。
- 新規のGemini文字起こしでは、同じ音声送信でGoogleに話者数の自動推定と話者分離を依頼します。Googleの番号を録音全体でそろえるための照合はPC内で行います。中断した処理は、当初の送信条件で続けます。
- Googleの有料枠で100分あたり約0.32米ドルという公表概算を表示します。実請求はプロジェクトのGoogle側の利用量で確認できます。 [公式料金](https://aistudio.google.com/docs/pricing#gemini-transcribe-1)

### OpenAI音声API

- 固定先: `https://api.openai.com/v1/audio/transcriptions`、要求model `gpt-transcribe`。
- 内容: decode/正規化した16kHz mono PCM16 WAV区間、固定model/JSON形式、日本語選択時の`languages[]=ja`。
- 送らない値: 元file名/path、話者表示名、話者埋込み、過去の本文、任意prompt。固定名`audio.wav`を使います。
- 方式: 正規TLS、proxyなし、redirect/cookie/自動Windows認証なし、一窓一回、600秒のrequest期限、有料自動再送なし。
- 既定の文脈優先は90秒目標/120秒最大、短VAD gapや話者交代を跨ぐ元PCM連続範囲です。120秒WAVは3,840,044byteです。
- 内部gapは圧縮せず送信時間/概算へ含みます。全録音のRAM展開や固定の録音時間上限は作りません。
- 品質欄で従来の話者区切り優先も選べます。同じgpt-transcribeで単独候補600秒/複数26秒、旧planの再開では境界を変更しません。
- session/connectionは一操作内だけ再利用し、各窓のrequest/秘密header/本文/contextはclosing終了まで所有します。
- 取消し/送信後不明は無料や課金停止を意味しません。自動再開せず、明示再認識は新規の別履歴として先頭から送信し得ます。

共有キーは文章改善と同じ現在ユーザーの保管targetです。UIは固定長ダミー、未編集は保持、新規保存はOFF既定です。
秘密はworkerのsecure ownerだけが持ち、平文設定・履歴・logへ保存しません。

## metadataと料金

明示API設定/更新/キーApply後、および当音声操作に必要な更新だけで固定Models GETと公開価格GETを使います。
Modelsは`https://api.openai.com/v1/models`、価格は`https://developers.openai.com/api/docs/pricing.md`です。
価格へAuthorizationを送らず、両GETへ音声/本文/path/話者情報を入れません。起動/local処理/履歴再読ではGET0です。
音声duration単価、text token単価、要求model、実model未通知、事前概算、観測usage、実請求未確認を分けます。
24時間を超える価格や時計巻戻りを有効と扱わず、未取得/未掲載/usage未通知を0料金へ変換しません。過去の料金snapshotは再計算しません。

## 結果・途中失敗・log

正式1.0.0の標準機能として、通常起動の診断を `%LOCALAPPDATA%\koefude\logs\diagnostics.jsonl` に既定で保存します（ADR1397）。
起動/終了、設定復元・適用、モデル検査/取得の入口と実段階、固定model ID、領域種別、件数/容量、
音声/API jobの段階・終端・時間・実backend・安全なerror codeだけを記録します。
各2MiB、現行と旧4世代（`diagnostics.1.jsonl`〜`.4.jsonl`）の計10MiBです。
新規folder/fileは現在ユーザーとSYSTEMのACLで作成し、明示隔離試験は同じ隔離stateのlogsへ保存します。
本文、音声、入力file名/fullpath、username、話者名、埋込み、APIキー、credential/header/body、
response ID、任意例外文字列は記録しません。自動送信しません。
固定容量queue/共有writer leaseの競合ではイベントを省略し、後続行の`dropped_total`へ累計を残します。
ログ障害で文字起こしや終了を失敗させず、強制終了/障害時の最後の記録を保証しません。
画面にログ閲覧/フォルダー操作は設けず、必要時に保存先を手動で確認します。

履歴は現在のWindowsユーザー専用領域へ保存します。Geminiの結果を含む履歴は使用した機能に応じてV10〜V12を使います。従来形式も読み込めます。原音声と埋め込みは複製しません。
各POST前intentと完全応答prefixの耐久ACK後だけ次へ進み、最終ACK前に完了としません。
音声API完了の原子置換直前で取消しを検査し、取消しが先ならCancelled prefix、置換が先なら耐久完了を優先します。
Failed/Cancelled/Interruptedでも整合した部分原文は保持し、閲覧/copy/明示exportできます。再読で未完を自動再送しません。
同じ行の明示再開は保存済み完全prefix（空textも含む）を再送せず、最初の不完全窓から新op/現キーrevision/当操作価格を使います。
前回のintent残存または未完応答のbillingが明確未送信でない時だけ、課金不明と重複課金の可能性を確認します。
再decode PCMの全field/SHA一致と同writerのupdate/plan/source/owner CAS、begin耐久ACK前に音声POSTをしません。
準備失敗は旧原文/recordを保持し、旧HTTPを今回の診断へ流用しません。準備中のrename/delete/staleも拒否します。
V8からの音声API拡張にあるrecord v2は最大64操作の価格・生成範囲・失敗/intent・試行量/課金不明を保全します。過去本文を複製せずindexで生成opを解決します。
旧record v1は読取だけでは変更せず、明示再開begin時だけv2へ拡張します。過去価格を現単価で再計算しません。
OpenAI音声APIの時刻は送信区間に基づきます。Geminiの時刻は検証できた単語時刻を使います。長い窓で話者と本文の対応を確定できない箇所は中立表示します。
原文を文章改善の採用と混同せず、部分原文から新しい文章改善を始めません。旧V1〜V7とAPI文章sidecar/digestを維持します。

履歴folder内の従来API専用イベントlogは、通常診断とは別に既存と同じ256KiB×2世代/現在ユーザーACL/非致命I/O/単一writer leaseです。
固定の音声用途・整数ID・検証model ID・区間/試行sample・固定状態/課金enum・UTC・HTTP/元通信codeだけを渡します。
本文、音声、元file名/path、話者名、自由文、response ID、キーは型に含めません。native VADのpath付きlogも抑止します。
telemetry、自動crash upload、音声cloud fallbackは追加していません。

実API品質/利用資格/実請求と、16GB実機/独立12GiB/長時間実録音/人手画面は人工試験から合格にしません。
