# 环境准备

---

## 一、设备侧

### 内核驱动（跨进程读内存）

本项目用的是 DFM 系列的 `enkernel` 驱动，Android 12 / kernel 5.10.101：

```
enkernel/
  dfm-android12-5.10.ko     驱动模块
  loader                    加载器
```

加载 + 验证：

```powershell
adb push dfm-android12-5.10.ko /data/local/tmp/
adb push loader /data/local/tmp/
adb shell 'su -c "insmod /data/local/tmp/dfm-android12-5.10.ko"'
adb shell 'su -c "chmod 755 /data/local/tmp/loader"'
adb shell 'su -c "/data/local/tmp/loader <pid> <addr>"'   # 试读
```

**为什么需要驱动**：普通 `ptrace` 会被反调试检测；`/proc/<pid>/mem` 在部分内核上受限。驱动层读最稳。

**注意**：不同内核版本要用对应驱动。换设备前先确认 `uname -r` 和内核配置。

### Root / KernelSU

```
KernelSU（或 Magisk）+ ZygiskNext
```

Zygisk 用于在目标进程空间注入（如果 ESP 要跑在游戏进程里）。

---

## 二、构建侧

### NDK

```
android-ndk-r30
arm64-v8a（或 armeabi-v7a，看目标）
android-26
c++_static
```

### CMake + Ninja

```powershell
cmake -B build -G Ninja `
  -DCMAKE_TOOLCHAIN_FILE=<ndk>/build/cmake/android.toolchain.cmake `
  -DANDROID_ABI=arm64-v8a `
  -DANDROID_PLATFORM=android-26 `
  -DANDROID_STL=c++_shared
cmake --build build
```

**产物**：一个 arm64 ELF（本项目命名为 `start.sh`，靠 `chmod +x` 后直接执行）。

### 图形层（如果要画东西）

- Vulkan + ImGui（本项目方案）
- 或 OpenGL ES + ImGui
- 需要注入到有渲染上下文的进程（游戏进程 / SurfaceFlinger）

---

## 三、分析侧

### Il2CppDumper

从 `global-metadata.dat` + `libil2cpp.so` 生成 `dump.cs`（含所有类和字段定义）。

```text
用法：Il2CppDumper.exe <libil2cpp.so> <global-metadata.dat> <out_dir>
产物：dump.cs  —— 这是后面所有偏移的底稿
```

**关键**：`dump.cs` 里能查到字段的**类型和顺序**，但没有运行时偏移。
运行时偏移要靠 [方法 M2/M3](09-METHODS.md) 和 [IDA MCP](07-IDA-MCP.md)。

### IDA + ida-mcp

见 [07-IDA-MCP.md](07-IDA-MCP.md)。

**要点**：IDA 里同时打开 `libil2cpp.so` 和 `libunity.so` 两个数据库，各占一个端口。
**Unity 原生结构（Transform/GameObject/Component）都在 `libunity.so` 里**，
IL2CPP 的游戏类结构在 `libil2cpp.so` 里。

---

## 四、ADB over WiFi

```powershell
adb tcpip 5555
adb connect <phone-ip>:<port>
adb devices
```

**注意**：本项目实际端口是 `40442`（不是默认 5555），每次重连后可能变化，先 `adb devices` 确认。

**禁忌**：**不要 kill zygote**（会断开无线 adb，要重新插线配）。

---

## 五、目录约定（本项目实际用的）

```
work/
  esp_src/              ESP 源码（CMake 工程）
    jni/src/Android_draw/draw_Gui.cpp        所有逻辑
    jni/include/Android_draw/cf_offsets.h    偏移常量
    build/start.sh                           产物
  enkernel_probe/       探针源码（probe1..probe59）
    probeN.cpp
    runN.sh
  kz_data_src/          交接文档 + 打包
    *.md
  repo_u3d/             本知识库
```

**探针和 ESP 分开的原因**：探针改了不影响 ESP 运行，用户可以一边玩一边探。

---

## 六、常用命令备忘

```powershell
# 找游戏进程
adb shell 'su -c "pidof <pkg>"'

# 看内存布局
adb shell 'su -c "cat /proc/<pid>/maps"'

# 部署 + 重启 + 验活（一条龙）
adb push build/start.sh /data/local/tmp/kz_esp/start.sh
adb shell 'su -c "sh /data/local/tmp/redeploy.sh"'
adb shell 'su -c "cat /data/local/tmp/kz_esp_status.txt"'

# 跑探针
adb push build/probeN /data/local/tmp/probeN
adb shell 'su -c "chmod 755 /data/local/tmp/probeN"'
adb shell 'su -c "/data/local/tmp/probeN $(pidof <pkg>)"'
```

---

## 七、踩过的环境坑

| 坑 | 现象 | 解决 |
|---|---|---|
| 无线 adb 端口变化 | `adb devices` 空 | 重新 `adb connect <ip>:<新端口>` |
| kill zygote | 无线 adb 断开 | 不要 kill；只能插线重配 |
| 驱动版本不匹配 | `insmod` 失败 / 读内存崩 | 换对应内核版本的 .ko |
| NDK 路径带空格/中文 | CMake 配置失败 | 工具链路径放英文目录 |
| OneDrive 同步目录 | 文件时间戳不更新，构建跳过 | 见 [D2](06-PITFALLS.md#d2-改了源码但-ninja-no-work-to-do) |
