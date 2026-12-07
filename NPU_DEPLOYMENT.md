# 银河麒麟 / 飞腾 X100 视频识别测试

此分支将 CCD 的框选模板跟踪断开，改为自动 YOLO 识别。视频仍由原有
libmpv 解码和显示；NPU 通过参考工程的 `phyAIEngine::execute_graph` 推理。
不依赖 ONNX Runtime，不会自动回退到 CPU 并将其计为 NPU 性能。

## 已带入的文件

来源：`E:/QTproject/ONNXRUNTIME2/opencvtest`。

- `third_party/phytium_npu/include/`：厂商头文件。
- `third_party/phytium_npu/lib/`：`libphyaiengine.so`、`libnpucompiler.so`、
  `libPHYDNN.so`、`libnpusession.so`、`libtvm_runtime.so`、`libphycustom.so`。
- `model/best_x100.{json,so,params,tar}`：配套编译模型；同时保留 `.n2d` 原始辅助文件。
- `labels/test.names`：对应类别文件，每行一类。
- `third_party/phytium_npu/SHA256SUMS.txt`：上述原始二进制、头文件及模型的校验值。

构建后模型和类别文件复制到可执行文件旁，NPU 动态库复制到 `lib/`。
构建还创建 `lib/libphydnn.so -> libPHYDNN.so`，满足厂商运行时的小写加载名。
这些 `.so` 已用 ELF 信息确认是 **AArch64**，不能在 Windows/x86 上运行。

## 目标机前提

需要 Qt 5.12 或更新的 Qt 5（Core、Quick、Gui、SerialPort、Gamepad、Network、
Widgets、QuickControls2，以及 QtQuick.Dialogs QML 模块）、OpenCV 4、libmpv
开发包和 Eigen3 头文件。使用与厂商 SDK 兼容的 OpenCV/C++ ABI。

对所附动态库逐个检查得到的系统依赖包括：
`libOpenCL.so.1`、`libcrypto.so.1.1`、`libgomp.so.1`、`libz.so.1`、
`libstdc++.so.6` 和标准 glibc 运行库。最高所需 glibc 符号版本为 **2.29**。
OpenCL 应使用飞腾板卡配套运行时。若系统版本不匹配，应更换匹配麒麟版本的
厂商 SDK 库，不要把其他架构的库或其他主版本的 libcrypto 改名替代。

X100 驱动由目标机提供，参考工程记录的设备为 `/dev/phy_npu0`，模块为
`phy_mem_npu`、`phy_npu`。本项目没有复制或自动加载内核模块：参考工程 `.ko`
只针对 `4.19.0.ft+` 内核，目标机应使用其内核对应的驱动。

```bash
uname -m
ldd --version
lspci -nn | grep -i '1db7:dc24'
ls -l /dev/phy_npu0
```

## 构建与运行

在目标机上，从工程根目录执行：

```bash
cmake -S . -B build-npu -DCMAKE_BUILD_TYPE=Release \
  -DKYLIN_USE_PHYTIUM_NPU=ON \
  -DCMAKE_PREFIX_PATH=/path/to/Qt5
cmake --build build-npu -j4

LD_LIBRARY_PATH="$PWD/build-npu/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
  ldd build-npu/kylinqt
LD_LIBRARY_PATH="$PWD/build-npu/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
  ldd build-npu/lib/libPHYDNN.so
LD_LIBRARY_PATH="$PWD/build-npu/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
  ldd build-npu/lib/libnpucompiler.so

bash ./run_kylinqt.sh
```

Qt 位于系统标准路径时省略 `CMAKE_PREFIX_PATH`；OpenCV 不在标准路径时增加
`-DOpenCV_DIR=/path/to/opencv/lib/cmake/opencv4`。三个 `ldd` 输出均不应出现
`not found`。也可以复制整个 `build-npu` 运行目录（包含模型、labels、lib、
protocols 和启动脚本）到目标机目录，从其中运行 `bash run_kylinqt.sh`；Qt、
libmpv、OpenCV 和系统驱动仍需在目标机安装。

AArch64 Linux 默认启用 NPU；其他平台默认编译无 NPU 的界面版本，模型加载
会明确报“不支持 NPU”，视频仍可播放。其他架构强行开启 NPU 时 CMake 直接报错。

## 模型导入与格式

登录后，CCD 面板默认加载可执行目录下的 `model/best_x100` 和
`labels/test.names`。点击“导入模型”，先选择 `.json`，再选择 `.names/.txt`。
同目录下必须有同名前缀 `.so/.params/.tar`。也可在启动前指定：

```bash
export KYLIN_YOLO_MODEL=/absolute/path/to/best_x100
export KYLIN_YOLO_LABELS=/absolute/path/to/test.names
bash ./run_kylinqt.sh
```

模型要求：固定 float32 NCHW `[1,3,416,416]` 输入；RGB、除以 255、等比
letterbox、补边 114；第一路输出为 float32 `[1,N,5+C]` 或 `[N,5+C]`，每行为
`cx,cy,w,h,objectness,class_scores...`，坐标已解码为输入图像像素。
当前模型第一路为 `[1,2535,6]`，其后两路原始辅助输出被忽略。支持按类别 NMS。
普通 `.onnx`、`.pt`、`.ro` 和不同输出布局的 YOLO 模型不能直接导入；先用
X100 SDK 编译成上述格式。输入形状、输出类型或类别数不匹配会明确报错。

## 测试与指标含义

1. 连接 CCD 视频，确认状态为 `X100 NPU · YOLO 已就绪`，无需框选。
2. 开启识别后，全画面绘制检测框、类别和置信度。面板显示目标数、最近一次
   预处理 + NPU + 后处理总耗时（ms），以及最近统计窗口的完成推理次数/秒。
3. 每约 5 秒日志输出 `[X100 YOLO]` 的平均耗时、推理频率、最近样本年龄。
   推理频率受输入视频帧率、30 Hz 采样上限和图像回读开销限制，**不是显示 FPS**，
   也不是纯 NPU 内核时间或摄像机到屏幕的端到端延迟。
4. 用同一视频分别“关闭识别”和“开启识别”，比较画面流畅度、目标框稳定性、
   CPU 占用和上述日志。首次加载/首次推理预热后再采集稳定区间。
5. 断流、切换源、旋转、关闭识别、导入新模型后，旧结果失效。未检测到目标时
   中心为 `(-1,-1)`；超过 500 ms 的检测结果不再显示或输出有效中心。
   NPU 慢于视频时最多保留一个在执行样本和一个最新待处理样本，不累积帧队列。

目标中心延续原 CCD 接口，采用最高置信度检测并还原到原图坐标；没有模板匹配
或跨帧目标身份关联，多目标场景可能切换到另一最高置信度目标。

## 已完成验证与限制

Windows / Qt 5.12.8 / MinGW / OpenCV 4.2 Release 构建通过；六项 CTest
通过。新增 `phytiumyolo_selftest` 使用模拟引擎运行实际预处理和解码代码，覆盖
RGB/NCHW、letterbox、坐标还原、分类 NMS、辅助输出、NaN、输出类型/类别不符、
引擎错误和无效模型。原显示坐标和协议自测也通过。

当前机器没有麒麟/X100 运行环境，尚未验证目标机链接、真实 NPU 执行、实时视频
检测精度及性能。因此本次结果不能用于宣称已达到某个 NPU FPS；这些需上板实测。
