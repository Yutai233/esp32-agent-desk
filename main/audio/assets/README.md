# 提示音来源与生成

供 ESP32 I²S 播放的文件都是 **22,050 Hz、单声道、16 位有符号小端裸 PCM（s16le）**，无 WAV 文件头。时长按样本数计算。

| 音效 | 文件 | 固定版本或本地来源 | 样本 / 字节 / 时长 |
| --- | --- | --- | --- |
| 待确认 | `approval.pcm` | Foley `success` / `glass` | 15,349 / 30,698 / 0.696100 秒 |
| 点击音 | `tick.pcm` | Foley `tick` / `default` | 2,890 / 5,780 / 0.131066 秒 |
| 本轮结束（可选，仅限本地） | [finished.local.pcm](<finished.local.pcm>) | 从用户本机 JiJiDown 提取的 [finished.wav](<../../../finished.wav>) | 24,837 / 49,674 / 1.126395 秒 |

## Foley（MIT）

使用 [Foley v2.9.0](https://github.com/eakbulut/foley/releases/tag/v2.9.0)，固定提交 [`d094376ce3c9e2ef8ae25525db852edf15bd283b`](https://github.com/eakbulut/foley/commit/d094376ce3c9e2ef8ae25525db852edf15bd283b) 的 [原始 `src/foley.js`](https://github.com/eakbulut/foley/blob/d094376ce3c9e2ef8ae25525db852edf15bd283b/src/foley.js)，未修改上游音效配方或主题。上游采用 MIT，保留 [Foley 的版权及许可全文](FOLEY-LICENSE.txt)。

[导出脚本](render_audio.py) 将经 SHA-256 校验的上游模块与导出页面仅在 `127.0.0.1` 提供给本机 Chromium；调用 `set({theme: 'glass', transpose: 0, space: 0.22}); toWav('success')` 和 `set({theme: 'default', transpose: 0, space: 0.22}); toWav('tick')`。`transpose` 和 `space` 沿用上游默认值。每次导出把合成器使用的 `Math.random` 的随机流种子固定为 `0x464f4c59`（32 位 LCG，乘数 `1664525`，增量 `1013904223`），使噪声和混响使用固定随机流。Foley 自己导出 44.1 kHz、16 位立体声 WAV；下混取 L/R 平均值，随后以 SciPy `resample_poly(x, 1, 2, window=('kaiser', 5.0), padtype='constant')` 抗混叠重采样，四舍五入、限幅到 int16，按小端写入裸 PCM。未额外调整增益。记录环境：Windows、Edge `158.0.4370.33`、NumPy `2.5.2`、SciPy `1.18.1`。同一环境重复生成时，`tick` 和 JiJiDown 本地素材逐字节一致；`approval` 的混响渲染实测有 6 个样本因浮点计算而差 1 LSB，因此再生成的 SHA-256 可能不同。

在仓库根目录运行（不需要浏览器登录）：

```powershell
python main/audio/assets/render_audio.py --browser 'C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe'
```

`--foley-js` 可指定本地已下载的上游模块，省去下载；源码哈希仍会检查。重复验证时可以指定 `--output-dir build-foley-assets/check`，避免覆盖现有文件。当前产物 SHA-256：

```text
approval.pcm  9cbb0cbc7a41634ba70241d5668e5f494cde4e24cfabdeaacc593b50fea5c7ec
     tick.pcm  5f609d754247f6f1672dbb1694179d5a679e436e9bd5c69335aebf76944fb1f7
```

## Finished（可选，仅限本地）

输入文件来自用户电脑的 `JiJiDownForWPF.exe` 嵌入资源 `JiJiDownForWPF.g.resources` → `resources/complete.wav`。本地原始 WAV 的 SHA-256 是 `5ce1479f76be30f29e7eb513752e1e8d417e0c7b784e4784823e077bc8f11a11`。原始录音来源和再分发授权未确认；**原始 WAV、PCM 和包含其音频的固件均不应公开分发**。公共构建应省略这个本地文件。WAV 和 PCM 分别在工程根目录的 [`.gitignore` 三条说明](<../../../.gitignore#L9-L11>) 中排除，勿强制加入版本控制。

本机要用时，在上面的命令末尾加入 `--finished-wav finished.wav`。脚本读取该 WAV 的 44.1 kHz 16 位单声道音频，用同一抗混叠重采样流程转换，不通过浏览器或网络传输该输入或产物。已提取文件的本地 PCM SHA-256：`4cf8d8ad098dba577c48ea41e4d9ccee44e57e9733038b2b689556caf0cc675a`。
