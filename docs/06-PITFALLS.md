# 弯路清单（核心）

每一条都是真实花掉的时间。**按"症状 → 错误做法 → 正确做法"组织**，卡住时直接搜症状。

---

## A. 数据源类弯路

### A1. 把"场景级共享表"当成"单角色骨架"

**症状**：骨骼能画，但形状是一根柱子 / 一团点 / 一个巨大的片。

**错误做法**：从角色的某个 Transform 字段出发，遍历它的子树，直接当骨架用。

**实测数据**：

| 时刻 | hierarchy 节点数 | 根数量 | 最大子树 | 包围盒 |
|---|---|---|---|---|
| 早期 | 232 | 1 | 177 | 0.52 × 0.90 × 0.97 m |
| 对局中 | 700 | 12 | 645 | 4.01 × **61.74** × 5.43 m |

节点数会涨，根会变多。**这个表是场景级的**，`men + 0xD0` 里存的只是一个索引（0 / 4 / 241），指向表里的位置。

**正确做法**：
- 用 `Transform.m_Children(+0x50)` 走**指针树**，不要用索引表
- 用 **GameObject 名字（GO+0x48）** 过滤出真正属于某个角色的节点

---

### A2. 模型有非 1 的缩放，忘了累积

**症状**：骨骼形状对了，但整体只有 0.14 米大 / 或者大得离谱。

**实测数据**：

```
fpsmen              scale = 1.00
斯沃特GR(Clone)     scale = 10.50   ← 模型导入缩放
M-bone              scale = 1.00
```

只乘"直接父节点"的 local scale，10.5 只影响一层，骨骼位置仍是 0.14m 量级。

**正确做法**：

```cpp
// 每个节点维护累积缩放
cum[0] = parent.cum[0] * local.s[0];
cum[1] = parent.cum[1] * local.s[1];
cum[2] = parent.cum[2] * local.s[2];

// 自己的局部偏移要乘【父的累积缩放】
sv[0] = local.p[0] * parent.cum[0];
sv[1] = local.p[1] * parent.cum[1];
sv[2] = local.p[2] * parent.cum[2];
```

修完包围盒从 `0.139 × 0.040 × 0.060` 变成 `1.464 × 0.424 × 0.627`。

---

### A3. 旋转只用了父节点的【局部】旋转 → 骨架趴着

**症状**：骨骼是躺下的 / 倒立的 / 斜着的。**头和骨盆的某个轴几乎相同**（说明人体高度方向被转走了）。

**实测诊断**：

```
M-bone Head   world=(-4.63, -36.10, 18.64)
M-bone Pelvis world=(-5.03, -36.03, 18.89)
→ y 只差 0.07m，x 差 0.40m，z 差 0.25m   ← 人体"高"跑到 XZ 平面上了
```

**根因**：计算子节点世界位置时用了 `parent.localRotation`。

**正确做法**：必须用**累积世界旋转**。

```cpp
// 位置
rotated = rotate(parent.WORLD_rotation, local.p * parent.cum);
world   = parent.world + rotated;

// 旋转累积（注意顺序：父 × 自己）
qmul(parent.wrot, local.q, myWrot);
```

**层级里常见的东西**（所以绝对不能漏）：

```
fpsmen            localQ = (0, 1, 0, 0)              ← 180° 绕 Y
斯沃特GR(Clone)   localQ = (-0.707, 0, 0, 0.707)     ← -90° 绕 X
smdimport         localQ = (-0.707, 0, 0, 0.707)     ← 又一个 -90° 绕 X
Scene Root        localQ = (0, -0.707, 0.707, 0)
M-bone Pelvis     localQ = (0.5, 0.5, -0.5, 0.5)
```

---

### A4. 按"序列化布局"读运行时对象

**症状**：某个关键字段读出来是 `0xABABABAB`（未初始化堆）、`1.0`、或者明显是垃圾。

**错误做法**：从 IDA 反编译的 `Transfer` 函数里拿到 `a1 + 0x178 = m_Bones`，就直接按 `native + 0x178` 读。

**为什么错**：`Transfer` 操作的是**序列化数据块**（资源文件布局），不是运行时 C++ 对象。两个方向的 Transfer（写 `sub_45A300` / 读 `sub_45A86C`）用同一组偏移，就是它在处理资源格式的铁证。

**正确做法**：
- Transfer 的偏移用来**理解字段语义**（知道有哪些字段、什么类型）
- 运行时偏移要另找途径：构造函数里看它清零了哪些偏移、渲染路径里看它读了哪些偏移
- 或者干脆换数据源（本项目最后从 GameObject 名字 + Transform 树拿到了骨骼，没用 SMR）

---

### A5. `hierarchy + 0x0C` 当成可靠的数组长度

**症状**：数组长度读出来 40 / 209 / 508 / 677 / 636 / 700，每次都不一样，越界崩溃。

**原因**：这个字段在动态增长/容量语义上不确定。

**正确做法**：
- 数组**容量**（+0x0C 附近）只用来做**上界保护**
- 真实元素靠**内容校验**：指针在合法段内、klass 指针可读、名称可读
- 遇到 `0xABABABAB` / `0xDDDDDDDD` 立即停止

---

### A6. 采样窗口里用户没操作 → 全是零

**症状**：探针采样 30 秒，所有字段"零变化"，误判该字段无用。

**原因**：手机放着不动，视角/位置根本不变。

**正确做法**：
- 让用户在采样期间**持续转动视角 + 走动**
- 或者反过来：**在 ESP 侧自记录**（把候选字段每帧写进日志），比另开探针窗口稳
- 判断"字段是否跟踪位置"时，用**多帧变化的方差**，不是单次取样

---

## B. 投影类弯路

### B1. focal 用了屏幕宽

**症状**：方框横向拉伸/压缩，离屏边缘时框飞出去。

**正确做法**：

```cpp
// 屏幕坐标中心
px = screenW * 0.5;
py = screenH * 0.5;

// focal 用【屏幕高】—— Unity 的 fov 是垂直 fov
focal = (screenH * 0.5) / tan(fov * 0.5);

sx = px + offx + (x / z) * focal;
sy = py + offy - (y / z) * focal;   // 注意 y 取反
```

本项目：`abs_ScreenX = max(w,h)`、`abs_ScreenY = min(w,h)`（横屏时 X>Y），focal 必须用 **Y**。

---

### B2. 把"远裁剪面"当成 fov

**症状**：fov 读出来 50.0，投影完全不对。

**实测**：

```
camera_native + 0x138 = 60.0   ← 真正的 fov
camera_native + 0x24  = 36.0   ← 另一个参数
camera_native + 0x34  = 50.0   ← far clip，不是 fov
```

**正确做法**：fov 要在 **50°~90°** 之间且**转动视角不变**。"50" 很可能是远裁剪面。

---

### B3. 用相机 Transform 的"局部坐标"当世界坐标

**症状**：投影中心永远在屏幕外。

**正确做法**：相机位置必须**沿父链累加**得到世界坐标；或者找游戏自己缓存的"相机世界变换"（本项目 `men + 0xD4` 那条链）。

---

## C. 类定位类弯路

### C1. 类验证只查名字

**症状**：扫描到几十个"命中"，用错的那个，后面全错。

**正确做法**：三重验证全过才算类：

```cpp
klass = hit_addr - 0x08;
// 1) namespaze 为空或是已知 namespace 偏移
uint32_t ns = read32(klass + 0x0C);
if (ns != 0 && ns != meta_base + kEmptyStringOffset) continue;
// 2) parent 名字必须是 MonoBehaviour
uint32_t parent = read32(klass + 0x2C);
if (read32(parent + 0x08) != meta_base + kMonoBehaviourNameOffset) continue;
// 3) static_fields 必须非 0
if (!read32(klass + 0x5C)) continue;
```

### C2. 大块内存读取失败就直接放弃

**症状**：`read(addr, buf, 0x10000)` 在某个段全程失败，但同一地址分成 4KB 读就成功。

**原因**：跨 4KB 页边界时驱动/页表处理差异。

**正确做法**：写分页读取工具，永远按 4KB 边界切分：

```cpp
while (size) {
    size_t chunk = min(size, 4096 - (addr & 0xFFF));
    if (!read_raw(addr, p, chunk)) return false;
    addr += chunk; p += chunk; size -= chunk;
}
```

---

## D. 工程类弯路

### D1. PowerShell 处理含中文的源码 → 全部乱码

**症状**：`读写.h` → `璇诲啓.h`，`绘图.h` → `缁樺浘.h`，源码里的中文注释变问号。

**原因**：`Get-Content | Set-Content -Encoding UTF8` 在默认 codepage 下往返转换。

**正确做法**：
- 中文源码**永远不用** PowerShell 做内容往返
- 需要改中文文件用 Python（`io.open(..., encoding="utf-8")`）或直接编辑工具
- 已经被破坏的文件用 Python 按行恢复，别二次转换

### D2. 改了源码但 `ninja: no work to do`

**症状**：明明改了 `.cpp`，构建说没事干。

**原因**：文件时间戳（OneDrive 同步、编辑器写入）没更新到比 .o 新。

**正确做法**：

```powershell
(Get-Item path\to\file.cpp).LastWriteTime = (Get-Date).AddSeconds(5)
Start-Sleep -Seconds 5
cmake --build build
```

### D3. 反复部署失败，越来越没耐心

**清单化部署，每步都验**：

```powershell
cmake --build build                       # 1. 构建（看 link 成功）
adb push build/start.sh /data/local/tmp/… # 2. 推送（看 1 file pushed）
adb shell 'su -c "sh …/redeploy.sh"'      # 3. 重启（看新 pid）
adb shell 'su -c "cat …/status.txt"'      # 4. 验活（看内容在变）
```

**卡住时先看 status 文件有没有在更新**——没更新说明进程根本没起来，不用往下调算法。

### D4. 反复失败后开始"猜"

不要连续三次盲改参数。每次改之前问：

- 我这次的改动能**验证**吗？（能打印出什么数字？）
- 如果没变好，能**排除**什么？

一个能打印关键计数的诊断输出，胜过十次参数微调。

---

## E. 骨骼专属弯路（最有价值的部分）

### E1. 从"控制器对象"找模型

`men` 上的 `Animator` 所在 GameObject 只有 7 个有效组件，没有渲染器。它是**控制器空对象**，模型在子节点/兄弟节点。

**正确做法**：

```text
1. 用 GameObject 名字判断身份（"fpsmen" / "斯沃特GR(Clone)" / "Scene Root" / "M-bone"）
2. 从有名字线索的节点出发遍历 children
3. 渲染器和骨架可能在不同分支上——分别沿 m_Father 上溯确认归属
```

### E2. 认为"递归遍历出来的 172 个节点就是骨架"

**实测**：遍历出 172~195 个节点，但大部分 `m_LocalPosition` 是 0 —— 它们是**空挂点**。

**正确做法**：**必须按名字过滤**。`M-bone` 前缀过滤后只剩 28 根，正好是人形骨架。

```
M-bone / M-bone Spine / Spine1 / Neck / Head / Pelvis
M-bone R|L Clavicle / UpperArm / Forearm / Hand / Finger0-2
M-bone R|L Thigh / Calf / Foot / Toe0
```

### E3. 认为"名字里带 Bone 就是骨骼"

实测同一棵树里还有 `M-bone Spine` 之外的干扰项（`sbs123`、`jbs123`、`tbs123`、`Up`、`Down` 这种辅助节点）。**用前缀 `M-bone` 严格匹配，不要用 `find("bone")`。**

---

## 附：一个可复用的判断表

| 症状 | 最可能的原因 | 先查什么 |
|---|---|---|
| 框飞出去 | focal 用了宽 / 相机位置是局部坐标 | 打印 focal 和相机世界坐标 |
| 框大小不对但位置对 | fov 错 / focal 错 | 打印 fov，确认在 50~90 |
| 骨架很小 | 缩放没累积 | 打印每层 scale |
| 骨架趴着 | 旋转没累积 | 打印头/骨盆的世界坐标，看哪个轴差得最多 |
| 骨架是柱子/一团 | 数据源是场景级共享表 | 打印节点数、根数、包围盒 |
| 骨骼部位缺失 | 名字过滤太严/太松 | 打印所有节点名字 |
| 关键字段是 0xABABABAB | 用了序列化偏移读运行时对象 | 换个数据源 |
| 数组越界 | 用了容量当长度 | 加内容校验 |
| 采样全零 | 用户没操作 | 让用户动起来 / 改自记录 |
| 改了没生效 | 时间戳没更新 | touch 源文件再构建 |
