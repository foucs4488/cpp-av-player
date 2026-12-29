# C++ 音视频播放器

[![Linux 和 Windows 播放测试](https://github.com/foucs4488/cpp-av-player/actions/workflows/test.yml/badge.svg)](https://github.com/foucs4488/cpp-av-player/actions/workflows/test.yml)

一个本地文件播放器。FFmpeg 负责解复用、解码、像素格式转换与音频重采样，SDL2 负责窗口、纹理、事件和音频输出。可以播放含音视频的文件，也可以播放纯视频或纯音频。

## 使用方法

构建后，将媒体文件路径作为唯一参数传给 `av_player`。例如在 Linux 下执行 `./build/av_player "clip.mkv"`，在 Windows 的 Visual Studio 多配置构建中执行 `.\build\Release\av_player.exe "clip.mkv"`。

| 操作 | 功能 |
| --- | --- |
| 空格 | 暂停或继续 |
| ← / → | 后退或前进 5 秒 |
| Home | 回到开头 |
| 鼠标左键点击窗口底部 24 像素 | 按进度条位置跳转 |
| Esc 或关闭窗口 | 停止播放 |

窗口标题显示当前时间和总时长。暂停期间跳转会移动进度条，保留原画面，继续播放时切换为新画面。纯音频文件没有视频画面。

## 构建与测试

需要 C++17、CMake 3.21 以上、FFmpeg 5.1 以上开发库和 SDL2。测试还需要 Python 3.8 以上，以及支持 lavfi、FFV1 和 PCM 的 ffmpeg 命令。仅构建播放器时可在配置命令中加入 `-DBUILD_TESTING=OFF`。

### Ubuntu 24.04

~~~bash
sudo apt install build-essential cmake pkg-config python3 ffmpeg libsdl2-dev \
  libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure -V
~~~

### Windows（Visual Studio 2022）

准备 FFmpeg 的 x64 共享库开发包，以及 SDL2 的 VC x64 开发包。FFmpeg 根目录中应有 `include`、`lib` 和 `bin`，SDL2 根目录中应有 `include` 和 `lib/x64`。将下面示例路径替换为本机目录。

~~~powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DFFMPEG_ROOT=C:/deps/ffmpeg -DSDL2_ROOT=C:/deps/SDL2
cmake --build build --config Release
ctest --test-dir build -C Release -V
~~~

若开发包不含 ffmpeg 命令，请单独准备命令行工具并在首行添加 `-DFFMPEG_EXECUTABLE=C:/tools/ffmpeg.exe`。运行时还需确保所用共享库的依赖可从程序目录或 PATH 找到。

### Windows（MSYS2 UCRT64）

在 UCRT64 终端中安装依赖，再通过 pkg-config 查找开发库。

~~~bash
pacman -S --needed mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,pkgconf,ffmpeg,sdl2-compat,python}
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build -V
~~~

## 播放流程

1. 解码线程读取本地媒体包，分别送给音频和视频解码器。视频转换成 RGBA，最多缓存 12 帧。队列满时通过条件变量等待主线程取帧。
2. 音频重采样成 48 kHz、双声道、16 位有符号 PCM。SDL 队列中已有至少半秒音频时，解码线程暂缓继续投递。
3. 主线程用音频末端时间戳减去 SDL 队列剩余时长，估计当前播放位置。音轨晚于画面开始时，先按稳态时钟显示视频，等到音频队首的播放时间再启动音频设备。只有视频或音频队列为空时，也使用稳态时钟。
4. 跳转时唤醒并回收解码线程，清理旧音频和视频帧，回退到关键帧，刷新解码器。跳过目标前的视频帧，裁去音频块中早于目标的采样。
5. 正常结束时排空解码器、重采样器和输出队列。退出时释放 FFmpeg 与 SDL2 资源。

## 自动化验证

`test_player.py` 在临时目录中生成 1.2 秒的动态测试图和静音音轨。无窗口模式使用 SDL 的虚拟音视频驱动和软件渲染器，不要求显示器、声卡或外部媒体。

| 用例 | 检查项 |
| --- | --- |
| 音视频联合播放 | 24 帧完整显示、重采样数量、最大队列长度及播放时长下限 |
| 纯视频 | 无音轨时由稳态时钟控制显示节奏 |
| 纯音频 | 无视频轨时仍能重采样并完成播放 |
| 音轨延迟 900 毫秒 | 起始偏移超过 12 帧队列容量，验证画面完整、采样数及总播放时长下限 |
| 暂停、继续、跳转 | 通过 SDL 事件队列注入按键后检查控制次数与显示帧数 |
| 损坏的容器 | 返回错误退出码 |
| 缺失文件 | 返回错误退出码 |

可用 `av_player --headless "clip.mkv"` 单独查看帧数、采样数及队列峰值。虚拟设备测试不衡量扬声器的物理延迟或真实显示效果。

## 实现范围与来源

播放流程参考 [FFmpeg n7.1.1 的 ffplay.c](https://github.com/FFmpeg/FFmpeg/blob/n7.1.1/fftools/ffplay.c)，本仓库用 C++17 独立实现，采用单解码线程、SDL 排队音频和主线程渲染。范围限定为本地、常规时间戳、音轨参数稳定的文件，不支持网络流、字幕或硬件解码。单帧上限为 3840 × 2160 个像素，跳转依赖容器索引和可用时长。

ffplay.c 使用 LGPL-2.1-or-later，FFmpeg 实际许可取决于构建选项，详见 [FFmpeg 许可说明](https://github.com/FFmpeg/FFmpeg/blob/n7.1.1/LICENSE.md)。[SDL2](https://www.libsdl.org/license.php) 使用 zlib 许可。本仓库不包含这些第三方库的二进制文件。

