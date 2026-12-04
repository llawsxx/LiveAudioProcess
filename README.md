# LiveAudioProcess

[中文](#中文) | [English](#english)

## 中文

Android 低延迟实时音频处理与路由工具，支持本机 DSP、USB Audio 和 Wi-Fi 音频传输。

## 功能

- 基于 Android AAudio 的低延迟音频输入与输出
- 内置麦克风音频来源选择：默认、MIC、CAMCORDER、VOICE_RECOGNITION、VOICE_COMMUNICATION、UNPROCESSED、VOICE_PERFORMANCE；自动保存，运行中切换会重开音频流
- 输入设备时钟校正：以本地输出设备为基准统计输入采样率，显示估算 Hz、漂移和补偿 ppm，通过平滑重采样补偿系统输入及 USB Host 输入；无本地输出时自动忽略补偿
- Wi-Fi 音频发送与接收
  - UDP / TCP 传输
  - PCM Float32、AAC-LC、Opus 编解码
  - 可调抖动缓冲和动态缓冲目标
  - 接收端基于 BUFFER 深度的音频时钟漂移校正
  - 校正幅度可调：1-200 ppm
- USB Audio / USB Host 音频设备支持：输入、输出可分别选择不同 USB 设备，同一设备共用连接
- 实时 DSP 处理链
  - 动态多段图形参数均衡器：自由添加 / 删除节点，可拖动频响曲线，支持峰值、高通、低通、陷波、带通、低搁架和高搁架
  - 谐波激励器：独立非线性支路，支持处理起点、驱动、添加量、高频上限、奇偶混合和输出增益，4× 过采样抗混叠
  - Convolution Reverb
  - 节点式图形动态处理：自由添加输入 / 输出电平映射点，支持直线或平滑曲线，自动列出真实压缩 / 扩展区间，位于混响之后、响度标准化之前
  - Limiter
  - Loudness processing
  - 独立峰值标准化：跟随近期立体声采样峰值自动调整增益，独立前视保护，可与原响度标准化分别启停
- 测试音源、WAV 文件播放（支持进度跳转）、波形和电平监视
- 音频干声 / 湿声录音，可选 16 / 24-bit 整数 PCM 或 32-bit Float WAV
- Jetpack Compose 用户界面

### USB 输入 / 输出设备

在控制台路由面板分别选择“USB 输入设备”和“USB 输出设备”，可使用同一台声卡，也可将设备 A 的输入经 DSP 送到设备 B 的输出。两侧设为自动选择时仍使用同一台默认 USB 声卡；旧版保存的 USB 设备会自动应用到两侧。

两个不同设备需要分别授予 USB 访问权限，并提供所需方向的音频接口。选用不同设备时，建议开启“输入设备时钟校正”，以输出时钟为基准补偿输入采样时钟偏差。当前仅支持一路立体声输入和一路立体声输出，不支持多设备混音或同时向多台 USB 设备输出。

某侧设备断开时，该侧暂回退到系统音频，恢复连接后自动尝试切回。同型号设备重连后若无法唯一对应，需要重新选择，避免将原本独立的输入、输出误合并到一台设备。双设备启动失败时会报告错误，不会静默改用另一台 USB 声卡。双设备组合仍需实机验证供电、格式、带宽及长时间运行稳定性。

### WAV 文件测试音源

控制台将输入设为“测试 Tone”，在“测试 Tone / 音乐”的信号类型中选择“WAV 文件”，选择文件并启动引擎即可播放。支持暂停 / 继续、播放结束后重新播放，以及拖动进度条向前或向后跳转；暂停、停止引擎或切换到其他音源时不会继续消耗文件进度。文件音频进入同一条 DSP 和录音链，面板上的电平、声道选择仍然生效（默认电平 −12 dB）。

“停止”按钮停止播放并将进度归零，保留当前文件以便再次播放；“释放文件”按钮关闭 WAV 文件句柄和读取线程，释放播放缓冲，回到未选择文件状态，不会修改或删除原文件。两者在引擎停止时也可使用，不会停止整个音频引擎；释放后需要重新选择文件。切换到其他输入源仍保留文件和进度，不会自动释放。

支持 RIFF/WAVE 的单声道、立体声，8 / 16 / 24 / 32-bit PCM 与 32-bit IEEE Float，以及上述格式的 WAVE_FORMAT_EXTENSIBLE；采样率范围 8～384 kHz。文件按引擎采样率播放，不同采样率使用线性插值转换，未加入专用抗混叠滤波；精确频响 / 高频测试建议文件与引擎采样率一致。暂不支持 RF64、RIFX、多声道、压缩编码 WAV。

通过系统文件选择器打开时，直接以只读文件描述符读取所选文件，不复制到应用存储，也不额外探测文件来源的定位能力。解析、读取或跳转时直接尝试所需的 seek，失败就提示错误，不回退复制；打开失败不会替换当前已加载的文件。后台线程分块解码到固定容量队列，不将整首音频载入内存。播放期间修改原文件或文件提供方中断读取可能影响播放；当前文件仅在应用进程内保留，进程结束后需重新选择。进度表示送入 DSP 的文件位置，跳转不会清空已有 DSP 尾音或输出设备缓冲。

验证：`python tests/wav_player_samples.py` 检查标准 / 生产优化下的格式解码、分块流式读取、采样率转换、暂停、跳转、重播、停止归零、释放 / 重载、并发播放时释放、不可定位来源拒绝及无效文件保护；`WavPlaybackStateTest` 检查 JNI 状态映射和时间显示；`WavFilePanelTest` 检查停止 / 释放按钮回调及禁用状态。

### 图形动态处理

处理链中位于混响之后、响度标准化之前。直接添加和拖动输入 / 输出映射节点，例如将原始 −20 dBFS 拉到 −10 dBFS，保持 (0, 0)，直线模式下该上侧区间就是 2:1 压缩。支持直线、保单调平滑曲线、删除节点与重置；编辑范围为 −96～0 dBFS，不设置正电平节点。下方列表由实际曲线斜率自动计算压缩 / 扩展区间及比例，不是多个处理器串联。配置自动保存；瞬态增益还受检测启动 / 释放影响。详细参数与验证方式见 [图形动态处理](docs/dynamics.md)。

### 峰值标准化

新增独立 DSP，默认关闭，位于原响度标准化之后、限制器之前；原响度标准化算法、参数和保存的设置保持不变。在处理链中启用“峰值标准化 Peak Normalize”，设置目标峰值、保护上限、仅提升音量、更新间隔与前视时间。若只希望按峰值调整音量，请关闭原响度标准化；同时开启会串联处理。

默认目标 −1.5 dBFS、保护上限 −1 dBFS。统计最近约 1 秒的采样峰值，平滑调整立体声公共增益；最大提升可设为 0～60 dB（默认 24 dB），低于 −60 dBFS 暂停提升。增益提升 / 降低时间可分别设置为 1～10000 ms（默认 600 / 80 ms），时间越短调整越快，独立保存并实时生效，不改变峰值保护的响应速度。统计窗口不额外缓存音频，新增音频延迟只有所选的 5～50 ms 前视。这里检测的是采样峰值，不是重建真峰值 dBTP。详细说明及测试见 [峰值标准化](docs/peak-normalization.md)。

### 录音

控制台“录音格式”面板中，DRY 干声与 WET 湿声可分别选择 16-bit PCM、24-bit PCM 或 32-bit Float，设置分别自动保存，录音期间锁定。例如可同时录制 DRY 24-bit PCM 和 WET 32-bit Float；首次使用独立选项时，两路沿用此前共用的格式设置。DRY 和 WET 均为立体声 WAV，文件采样率固定为开始录音时的引擎采样率。32-bit 使用 IEEE Float32 浮点 WAV，保留内部浮点样本及超出 ±1 的有限数值，不在文件写入阶段额外量化或削波；16 / 24-bit 使用整数 PCM，超出满幅时会削波。浮点格式不能恢复音源、采集或 DSP 中已经丢失的精度和已经发生的削波。

USB Host 和系统麦克风的 DRY 在采集回调中直接分流到独立录音队列，位于监听输入队列之前，因此不受监听输入积压清空、监听输入环形缓冲溢出或输出反压导致的监听丢帧影响。WET 继续使用原有实时 DSP，处理完成后、写入监听输出前独立入队，不额外运行第二套 DSP；监听输入丢帧仍会影响 WET。Wi-Fi 和测试音源的 DRY 仍从处理线程取得，不属于采集回调隔离范围。

两路录音队列均按开始录音时的引擎采样率预分配至少 2 秒的帧容量，不会主动清空；后台线程负责格式转换和文件写入。若录音队列满、写入失败或达到标准 RIFF/WAV 约 4 GiB 的大小上限，会停止录音并提示错误，而不是静默跳过音频。采集设备自身断流、USB 传输丢包等发生在分流之前的问题仍无法由录音队列修复。

DRY 保留输入自身的采样时间基准，不跟随监听输出的时钟校正；输入标称采样率与文件采样率不同时，由录音线程独立做标称采样率转换。设备切换后的采样率变化也由录音线程转换到原文件采样率。因此 DRY / WET 不保证逐帧对齐，发生监听清空或时钟漂移时，文件长度也可能不同。

## 技术栈

- Kotlin
- C / C++
- Android AAudio
- JNI
- Jetpack Compose
- Opus
- FDK-AAC
- libusb / USB Audio

## 构建

```bash
./gradlew :app:assembleDebug
```

Windows:

```powershell
.\gradlew.bat :app:assembleDebug
```

### GitHub Actions 发布签名 APK

工作流文件为 `.github/workflows/build-release.yml`，在 GitHub 的 `Actions` 页面手动运行 `Build and Release APK` 即可编译并创建 Release。发布工作流要求使用固定的 Android 签名密钥，签名密钥不能提交到仓库。

首次配置签名密钥（PowerShell）：

```powershell
keytool -genkeypair -v -keystore LiveAudioProcess-release.jks -alias liveaudioprocess -keyalg RSA -keysize 2048 -validity 10000
$base64 = [Convert]::ToBase64String([IO.File]::ReadAllBytes(".\LiveAudioProcess-release.jks"))
Set-Clipboard $base64
```

在仓库 `Settings → Secrets and variables → Actions` 中添加以下 Secrets：

- `ANDROID_KEYSTORE_BASE64`：上一步复制的 Base64 内容
- `ANDROID_KEYSTORE_PASSWORD`：生成密钥库时设置的密码
- `ANDROID_KEY_ALIAS`：`liveaudioprocess`
- `ANDROID_KEY_PASSWORD`：该别名对应的密码

请妥善备份 `.jks` 文件和密码；以后发布更新必须继续使用同一签名密钥，否则 Android 会把它视为不同应用。`.jks` 文件不应提交到 Git。工作流缺少任一签名 Secret 时会直接失败，不会发布未签名 APK。

## 使用说明

处理链中的图形参数均衡器不设固定频段数，按实际节点数量动态分配。初始为空，双击曲线空白处可在对应频率和增益位置添加节点，也可点击“添加节点”；支持删除选中节点、清空全部，节点及数量会自动保存。空 EQ 为平直直通，节点越多实时处理开销越大，实际可用数量取决于设备性能。点击编号或曲线节点选中频段，编号列表可横向滚动；左右拖动节点调频率，峰值和搁架类型还可上下拖动调增益。下方可选择滤波类型、调整 Q 值、单独旁路频段或复位本段。频率轴为对数刻度，增益范围为 ±24 dB，Q 范围为 0.1–20；高通和低通为二阶 12 dB/oct。上限频率随 DSP 采样率限制在奈奎斯特频率以下。

彩色细线表示各频段响应，白线表示已开启频段的合成响应；这是滤波器频响，不是实时 FFT 频谱。整体 DSP 或 EQ 关闭时曲线仅用于配置预览。原生处理使用双精度 IIR，参数改变时进行约 5 ms 的系数平滑，不引入额外的前视缓冲；曲线只在参数或采样率变化时重新计算。新 EQ 默认平直，不迁移旧 EQ 参数，其他 DSP 设置不受影响。

谐波激励器默认关闭，处理顺序为 EQ → 谐波激励 → 卷积混响 → 响度标准化 → 限制器。启用整体 DSP 和激励器开关后，先选取处理起点以上的声音，在独立支路生成奇次 / 偶次谐波，经去直流、高低通及抗混叠滤波后叠加回干声；它不是普通高频 EQ，也不依赖 FFT。奇次支路使用软饱和残差，偶次支路使用软饱和信号的平方，比例滑块是支路混合权重，不是实际谐波能量百分比。高通起点不是硬切边界，输出还会随采样率和抗混叠滤波滚降限制高频。生成的谐波属于音色处理，不是恢复原本丢失的细节。

激励器默认处理起点 3 kHz、驱动 12 dB、添加量 15%、高频上限 16 kHz、偶次混合 25%、输出增益 0 dB；可先用 5–15% 添加量对比试听，驱动越大不等于音质越好，注意齿音、底噪和输出余量。干声不增加整块缓冲，4× 过采样使用双精度、129 抽头 FIR 插值 / 抽取，谐波支路有约 32 个原采样帧的滤波延迟（48 kHz 下约 0.67 ms），再加上高低通的相位变化；混合本身会影响音色，不是相位透明处理。零添加量且输出增益为 0 dB 时直通；开关、驱动、添加量、混合和输出增益约 5 ms 平滑过渡，关闭后清空支路状态。配置自动保存，关闭整体 DSP 后激励支路也会短暂淡出。EQ 面板曲线只表示 EQ，本身不包含非线性激励器的谐波。开启激励器会增加实时 CPU 开销，需根据设备性能选择使用。

顶部固定显示引擎和录音控制。点击“开始引擎”启动；停止时需将左侧滑块向右拖到末端并松手，点击滑轨或未拖到位不会停止引擎。录音按钮在引擎启动后可用，录音时显示计时，再次点击停止录音。

选择“内置麦克风”后，可在“系统输入”面板设置音频来源，并在启动后查看 AAudio 返回的实际采集来源。默认选项保持原有采集行为；自定义来源需要 Android 9+，VOICE_PERFORMANCE 需要 Android 10+。设备可能对不同来源采用不同的麦克风和处理链，UNPROCESSED 的实际效果取决于硬件支持。

两台手机进行 Wi-Fi 音频传输时：

1. 发送端选择 Wi-Fi 输出并填写接收端 IP 和端口。
2. 接收端选择 Wi-Fi 输入并监听相同端口。
3. 两端使用相同的采样率、声道数和编码格式。
4. 如两台手机的音频时钟存在偏差，在接收端开启 `CLOCK DRIFT CORRECTION`。
5. 根据 BUFFER 稳定性调整校正幅度，范围为 `1-200 ppm`。

“输入设备时钟校正”默认开启，可在控制台单独关闭并自动保存。初次统计至少需要 5 秒；页面显示相对于输出设备时钟的输入采样率，不是以外部精密时钟测得的绝对频率。优先使用 AAudio 时间戳，不可用时使用回调帧计数；USB Host 使用传输帧计数，包含调度抖动，估算值会随统计窗口逐步稳定。补偿在输入端、DSP 之前进行，包含少量缓冲深度反馈，总补偿限幅 ±5000 ppm。没有本地音频输出、时钟失效或切换设备时，不使用过期估算；测试音源和 Wi-Fi 接收保留各自原有逻辑，Wi-Fi 接收的 BUFFER 时钟校正设置不变。

原生时钟校正模拟测试（需 GCC）：

```powershell
New-Item -ItemType Directory -Force app/build/clock-tests
gcc -std=c11 -O2 -Wall -Wextra -Werror -I app/src/main/cpp app/src/main/cpp/input_clock_correction.c app/src/test/cpp/input_clock_correction_test.c -lm -o app/build/clock-tests/input_clock_correction_test.exe
./app/build/clock-tests/input_clock_correction_test.exe
```

## GitHub Topics

```text
android
android-audio
audio-processing
low-latency-audio
audio-dsp
wifi-audio
usb-audio
aaudio
opus
aac
pcm
kotlin
cpp
jetpack-compose
```

## 状态

项目处于持续开发阶段。不同 Android 设备对 AAudio、USB Audio、电池电流计量和低延迟路径的支持可能存在差异。

## English

Android low-latency real-time audio processing and routing tool with built-in DSP, USB Audio, and Wi-Fi audio streaming.

### Features

- Low-latency audio input and output based on Android AAudio
- Built-in microphone source selection: default, MIC, CAMCORDER, VOICE_RECOGNITION, VOICE_COMMUNICATION, UNPROCESSED, and VOICE_PERFORMANCE; saved automatically, with stream reopening when changed during capture
- Input device clock correction: estimates and displays the input sample rate relative to the local output clock, then smoothly resamples system and USB Host input before DSP; bypassed when there is no local output clock
- Wi-Fi audio sender and receiver
  - UDP / TCP transport
  - PCM Float32, AAC-LC, and Opus codecs
  - Configurable jitter buffer and dynamic buffer target
  - Receiver-side audio clock drift correction based on buffer depth
  - Adjustable correction limit from 1 to 200 ppm
- USB Audio / USB Host device support with independent input/output device selection and shared connections when both use the same device
- Real-time DSP chain
  - Dynamic multiband graphical parametric equalizer with freely added/removed nodes, draggable responses, bell, high/low-pass, notch, band-pass, and high/low-shelf filters
  - Harmonic exciter with selectable high-frequency processing, drive, additive amount, tone, even/odd blend and output gain; 4× oversampling and anti-alias filtering
  - Convolution reverb
  - Limiter
  - Loudness processing
- Test tone source, waveform, and level monitoring
- Dry / wet audio recording with selectable 16 / 24-bit integer PCM or 32-bit Float WAV
- Jetpack Compose user interface

### Technology Stack

- Kotlin
- C / C++
- Android AAudio
- JNI
- Jetpack Compose
- Opus
- FDK-AAC
- libusb / USB Audio

### Build

```bash
./gradlew :app:assembleDebug
```

Windows:

```powershell
.\gradlew.bat :app:assembleDebug
```

### Usage

For Wi-Fi audio streaming between two phones:

1. On the sender, enable Wi-Fi output and enter the receiver IP address and port.
2. On the receiver, enable Wi-Fi input and listen on the same port.
3. Use the same sample rate, channel count, and codec on both devices.
4. Enable `CLOCK DRIFT CORRECTION` on the receiver when the two audio clocks drift apart.
5. Adjust the correction limit between `1-200 ppm` while watching BUFFER stability.

### GitHub Topics

```text
android
android-audio
audio-processing
low-latency-audio
audio-dsp
wifi-audio
usb-audio
aaudio
opus
aac
pcm
kotlin
cpp
jetpack-compose
```

### Status

This project is under active development. AAudio, USB Audio, battery current metering, and low-latency audio path support may vary across Android devices.
