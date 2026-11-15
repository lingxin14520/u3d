# 构建与部署

---

## 一、构建

```powershell
cmake --build build
# 期望最后一行：[N/N] Linking CXX executable start.sh
```

### "ninja: no work to do" 但明明改了源码

**原因**：文件时间戳没比 .o 新（OneDrive 同步、编辑器写入都可能造成）。

**解决**：

```powershell
(Get-Item path\to\file.cpp).LastWriteTime = (Get-Date).AddSeconds(5)
Start-Sleep -Seconds 5
cmake --build build
```

**为什么加 AddSeconds(5) 再 Sleep**：OneDrive 会重写时间戳，留个余量。

---

## 二、部署（四步，每步都要验）

```powershell
$adb = "<platform-tools>\adb.exe"

# 1. 推送
& $adb push build\start.sh /data/local/tmp/kz_esp/start.sh
#    期望：1 file pushed

# 2. 重启
& $adb shell 'su -c "sh /data/local/tmp/redeploy.sh"'
#    期望：=== esp pid === <新 pid>

# 3. 等进程稳定
Start-Sleep -Seconds 8

# 4. 验活
& $adb shell 'su -c "cat /data/local/tmp/kz_esp_status.txt"'
#    期望：内容在变（比如 "players 4, camera transform ok"）
```

**第 4 步内容不变 = 进程没起来，不要再调算法。**

---

## 三、redeploy.sh 模板

```sh
#!/system/bin/sh
# 杀掉旧的
pkill -f "/data/local/tmp/kz_esp/start.sh"
sleep 1

# 启动新的
cd /data/local/tmp/kz_esp
chmod 755 start.sh
nohup ./start.sh > /data/local/tmp/kz_esp.log 2>&1 &
sleep 2

# 报告 pid
echo "=== esp pid ==="
pidof start.sh
```

**注意**：不要 `pkill zygote`（会断开无线 adb）。

---

## 四、状态文件与配置

```
/data/local/tmp/kz_esp_status.txt      运行状态（每帧或定期写）
/data/local/tmp/kz_draw_config.ini     配置持久化（偏移、开关）
/data/local/tmp/kz_esp.log             标准输出/错误
```

**状态文件的价值**：不接屏幕也能知道进程活着、数据在更新。

```cpp
void SetStatus(const char* fmt, ...) {
    FILE* f = fopen("/data/local/tmp/kz_esp_status.txt", "w");
    if (!f) return;
    vfprintf(f, fmt, args);
    fclose(f);
}
```

**性能提示**：每帧写文件很慢（尤其 Android 的 /data）。用"每 30 帧写一次"或"内容变化才写"。

---

## 五、配置持久化

```cpp
void SaveConfig() {
    FILE* f = fopen("/data/local/tmp/kz_draw_config.ini", "w");
    fprintf(f, "offx=%.1f\n", g_cfg.offset_x);
    fprintf(f, "offy=%.1f\n", g_cfg.offset_y);
    fprintf(f, "maxdist=%.1f\n", g_cfg.max_distance);
    ...
}

void LoadConfig() {
    // 读不到就用默认值
}
```

**为什么要持久化**：偏移微调是反复试出来的，重启就丢会让人崩溃。

---

## 六、UI 布局建议

**本项目实际布局**（ImGui）：

```
Tab "Draw":
  [x] Box          [x] Name(Team label)   [x] HP
  [x] Distance     [x] Line               [x] Bones
  Slider MaxDist 50..800
  诊断行: Bones: N input edges / M joints / P projected / K drawn

Tab "Camera":
  pos  x y z
  fwd  x y z
  fov  value
  OffX [ -10 ][ -1 ] value [ +1 ][ +10 ] Reset
  OffY [ -10 ][ -1 ] value [ +1 ][ +10 ] Reset
```

**关键**：Camera 页一定要有 **±1 / ±10 微调按钮**。手指在手机上拖 slider 精度不够，
按钮能快速收敛到个位数精度。

---

## 七、日志与诊断

**在 UI 里直接显示诊断计数**，比看 logcat 快得多：

```cpp
ImGui::Text("Bones: %zu input edges / %zu joints / %zu projected / %zu drawn",
            edgeCount, jointCount, g_bones_projected, g_bones_visible);
```

**为什么四个计数都要有**：

| 计数 | 含义 | 排查方向 |
|---|---|---|
| `input edges` | 生成的骨骼对数 | 0 = 数据源没取到 |
| `joints` | 关节点数 | 太少 = 名字过滤太严 |
| `projected` | 投影成功的点数 | 少 = 在相机后面/坐标错 |
| `drawn` | 实际画出的线数 | 0 但 input>0 = 索引不匹配 |

**本项目就是靠这四个数定位了"0 edges"的假象**（统计读了废弃的容器，实际连线数据在另一个 vector）。

---

## 八、目录结构

```
work/esp_src/
  jni/
    src/
      main.cpp                              入口、屏幕尺寸
      Android_draw/
        draw_Gui.cpp                        所有 ESP 逻辑
        读写.h                               读队列 + read_raw
        enk_backend.h                        驱动适配层
        绘图.h                               屏幕尺寸/初始化
    include/
      Android_draw/
        cf_offsets.h                        偏移常量（唯一真相源）
        imgui/                                ImGui
  CMakeLists.txt
  build/start.sh                             产物
```

**关键约定**：**所有偏移只写在 `cf_offsets.h` 里**，其他文件只引用。换游戏只改这一个文件。
