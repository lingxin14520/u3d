# 相机与投影

一切绘制的地基。**这里错一点，后面全错，而且症状会伪装成"偏移不对"，让人一直调参数。**

---

## 一、相机世界变换

### 两条路

**路 A：从相机的 Transform 沿父链累加**

```cpp
// 相机 men 字段（比如 myca）→ managed
uint32_t camNative = read32(camManaged + 0x08);
// 沿 hierarchy 父链累加 TRS（见 M7）
```

**路 B：游戏缓存的相机世界变换**（更省事）

本项目实测：`men + 0xD4`（命名 `myteans` 的 Transform）沿父链累加，
得到的就是**相机世界变换**（位置 + 朝向）。

**验证方法**：转动视角时，position 不变、rotation 变化。如果 position 跟着转，说明拿的是别的东西。

### 需要的三个量

```text
camera_pos  : float3
camera_forward : float3（或四元数 → 转成前向量）
fov         : float
```

---

## 二、fov 的坑

**实测同一相机对象上三个类似 fov 的值**：

```
camera_native + 0x138 = 60.0    ← 真正的 fov（垂直）
camera_native + 0x24  = 36.0    ← 另一个参数
camera_native + 0x34  = 50.0    ← far clip（不是 fov！）
```

**判断标准**：

- 真 fov：**50~90 度**，且**转动视角不变**
- far clip：可能是 50 / 100 / 1000，也可能跟着场景变

**别拿 50 当 fov** —— 本项目一开始就是这么错的。

---

## 三、投影公式

```cpp
// 屏幕中心
const float cx = screenW * 0.5f;
const float cy = screenH * 0.5f;

// focal：必须用【屏幕高】。Unity 的 fov 是垂直 fov。
const float focal = (screenH * 0.5f) / tanf(fov * 0.5f);

// 世界 → 相机空间
float dx = world.x - cam.x;
float dy = world.y - cam.y;
float dz = world.z - cam.z;

// 相机空间 → 屏幕
float sx = cx + offx + (dx / dz) * focal;
float sy = cy + offy - (dy / dz) * focal;
```

### 三个必须记住的点

| 点 | 说明 |
|---|---|
| **focal 用屏幕高** | 本项目一开始用了宽（`abs_ScreenX = max(w,h)`），方框横向拉伸且边缘飞出去 |
| **y 取反** | 屏幕 y 向下增长，世界 y 向上增长 |
| **dz 必须 > 0** | 在相机后面的点要剔除，否则投到屏幕另一侧（镜像） |

### 带旋转时

如果世界点和相机不在同一坐标系（大多数情况），要先转到相机空间：

```cpp
// forward = 相机前向量, right = 相机右向量, up = 相机上向量
float dx = world.x - cam.x, dy = world.y - cam.y, dz = world.z - cam.z;

float cz = dx*forward.x + dy*forward.y + dz*forward.z;   // 深度
float cx_ = dx*right.x  + dy*right.y  + dz*right.z;      // 右
float cy_ = dx*up.x     + dy*up.y     + dz*up.z;         // 上

if (cz < 0.1f) return false;                             // 剔除

float sx = screenW*0.5f + offx + (cx_ / cz) * focal;
float sy = screenH*0.5f + offy - (cy_ / cz) * focal;
```

**本项目实际用的是简化版**（直接从世界坐标除 dz），因为相机朝向与场景主轴近似对齐，
加上 offx/offy 手工微调就够了。**但换游戏不要假设这一点**，用完整版更稳。

---

## 四、验证清单

按顺序验证，每步都要过：

```text
① 准星对准敌人 → 方框中心在屏幕中心（±20px）
   失败 → 相机世界变换错（回第一节）

② 敌人左移 → 方框左移（不反向）
   失败 → right 向量或 x 符号错

③ 敌人靠近 → 方框变大
   失败 → focal 错 / 用了屏幕宽

④ 走向敌人 → 方框向下扩大（头在上）
   失败 → y 符号错（少负号）

⑤ 转身 180° → 方框消失（敌人到背后）
   失败 → 没有 dz > 0 剔除

⑥ 敌人上下楼 → 方框跟着上下（不是原地不动）
   失败 → 位置字段是 2D 的 / y 分量恒 0
```

---

## 五、偏移（offx/offy）什么时候该调

**只有在 ①②③④⑤⑥ 全过之后，才允许微调 offx/offy。**

它们只该修正**细微的系统性偏差**（比如模型中心 vs 脚底的位置差 20~50px）。

**本项目最终值**：`offx = 43.0`、`offy = -64.0`（1980×1080 横屏，maxdist 800）。

**如果 offx 要调到 100 以上才能对上，说明相机或投影有本质错误，不是偏移问题。**

---

## 六、实测数据（参照）

```
相机世界变换来源：men + 0xD4（myteans）→ native → hierarchy 父链累加
fov 来源：         cam_native + 0x138 = 60.0
屏幕分辨率：       1980 × 1080（横屏，X > Y）
abs_ScreenX = 1980, abs_ScreenY = 1080
focal = 1080 * 0.5 / tan(30°) = 935.3
最终 offx = 43.0, offy = -64.0
```
