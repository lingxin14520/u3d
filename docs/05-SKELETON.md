# 骨骼提取：完整正确路径

这是本项目耗时最长的部分。**先看这份，能省掉大部分弯路。**

---

## 一句话流程

```text
角色根 Transform(native)
  → 遍历 m_Children(+0x50)（native 指针树）
  → 每个节点从层级条目读 TRS
  → 累积【世界旋转】+【累积缩放】算世界坐标
  → 用 GameObject 名字(GO+0x48) 过滤 "M-bone*"
  → 沿父链找最近的骨骼祖先连线
```

---

## 为什么不能"直接遍历子树"

`teans`（本项目的角色根，名字 `fpsmen`）的 `hierarchy` 是**场景级共享表**：

| 时刻 | 节点数 | 根数 | 最大子树 | 包围盒 |
|---|---|---|---|---|
| 早期 | 232 | 1 | 177 | 0.52 × 0.90 × 0.97 m |
| 对局中 | 700 | 12 | 645 | 4.01 × **61.74** × 5.43 m |

**这不是一个人的骨架，是整张地图。** 而且索引会随节点数增长而漂移。

---

## 正确实现（核心代码）

### 1. 读节点 TRS

```cpp
struct Trs { float p[3]; float q[4]; float s[3]; };

bool readTrs(uint32_t native, Trs& t) {
    uint32_t hy = read32(native + 0x20);      // hierarchy
    int32_t  idx = read32(native + 0x24);     // node index
    if (!hy || idx < 0) return false;
    uint32_t base = read32(hy + 0x10);        // entries
    if (!base) return false;

    uint8_t ent[0x30];
    if (!read_raw(base + idx * 0x30, ent, sizeof(ent))) return false;

    memcpy(t.p, ent + 0x00, 12);              // position
    memcpy(t.q, ent + 0x10, 16);              // rotation (xyzw)
    memcpy(t.s, ent + 0x20, 12);              // scale
    return true;
}
```

### 2. 世界坐标累加（**最容易写错的地方**）

```cpp
struct WNode {
    uint32_t native;
    int      parent;      // 在 wnodes 里的下标
    float    world[3];
    float    wrot[4];     // 累积世界旋转
    float    cum[3];      // 累积缩放
};

// 计算
float w[3]   = { t.p[0], t.p[1], t.p[2] };
float cum[3] = { t.s[0], t.s[1], t.s[2] };
float wrot[4]= { t.q[0], t.q[1], t.q[2], t.q[3] };

if (parent >= 0) {
    const WNode& pn = wnodes[parent];

    // ① 局部偏移先乘【父的累积缩放】
    float sv[3] = { w[0]*pn.cum[0], w[1]*pn.cum[1], w[2]*pn.cum[2] };

    // ② 用【父的累积世界旋转】旋转
    float x = pn.wrot[0], y = pn.wrot[1], z = pn.wrot[2], qw = pn.wrot[3];
    float tx = 2.0f*(y*sv[2] - z*sv[1]);
    float ty = 2.0f*(z*sv[0] - x*sv[2]);
    float tz = 2.0f*(x*sv[1] - y*sv[0]);
    w[0] = pn.world[0] + sv[0] + qw*tx + (y*tz - z*ty);
    w[1] = pn.world[1] + sv[1] + qw*ty + (z*tx - x*tz);
    w[2] = pn.world[2] + sv[2] + qw*tz + (x*ty - y*tx);

    // ③ 累积旋转 = 父累积 × 自己局部
    qmul(pn.wrot, t.q, wrot);

    // ④ 累积缩放 = 父累积 × 自己局部
    cum[0] = pn.cum[0] * t.s[0];
    cum[1] = pn.cum[1] * t.s[1];
    cum[2] = pn.cum[2] * t.s[2];
}
```

**这四步里任何一步写错，结果都会"看起来对但其实是错的"**：

| 漏了哪步 | 现象 |
|---|---|
| ① 用 local scale 而不用累积 scale | 骨架只有 0.14m 大（模型有 10.5 倍缩放） |
| ② 用 parent.localRotation 而不用累积旋转 | 骨架趴着/倒着（丢了 180°Y 和两层 -90°X） |
| ③ 旋转乘法顺序反了 | 肢体朝奇怪方向扭 |
| ④ 只乘一层 scale | 同上 |

### 3. 用名字过滤（**关键**）

```cpp
bool isBone(uint32_t native) {
    uint32_t go = read32(native + 0x1C);        // Component.m_GameObject
    if (!go) return false;
    uint32_t sp = read32(go + 0x48);            // GameObject.m_Name
    if (!sp) return false;
    char nm[16] = {};
    if (!read_raw(sp, nm, 15)) return false;
    return strncmp(nm, "M-bone", 6) == 0;
}
```

**不过滤的话**：遍历出 172~195 个节点，大部分 `m_LocalPosition` 是 0（空挂点），画出来是一团。

**过滤之后**：正好 28 根，人形骨架。

### 4. 连线

沿着记录的 parent 链往上找**最近的一个也是骨骼的祖先**：

```cpp
int pi = cur.parent;
int guard = 0;
while (pi >= 0 && guard++ < 64) {
    if (jointOfNode[pi] >= 0) {          // 这个祖先也是骨骼
        bones.push_back({jointOfNode[pi], myJoint});
        break;
    }
    pi = wnodes[pi].parent;              // 继续往上
}
```

**为什么不用 `m_Father`**：`m_Father` 也是可用的（Transform+0x60），但 BFS 时自己记的 parent 链更快，且避免重复读内存。

---

## 实测结果（作为参照）

```
M-bone              world=(-5.03, -36.03, 18.89)
M-bone Spine        world=(-5.10, -36.06, 18.79)
M-bone Spine1       world=(-5.09, -36.09, 18.64)
M-bone Neck         world=(-4.72, -36.10, 18.69)
M-bone Head         world=(-4.63, -36.10, 18.64)
M-bone Pelvis       world=(-5.03, -36.03, 18.89)
M-bone R Thigh      world=(-4.93, -36.03, 18.89)
M-bone R Calf       world=(-5.29, -35.95, 18.54)
M-bone R Foot       world=(-4.89, -35.95, 18.87)
M-bone L Thigh      world=(-5.14, -36.03, 18.89)
M-bone L Calf       world=(-5.62, -36.16, 18.77)
M-bone L Foot       world=(-5.13, -36.16, 18.94)

bone bbox extents = (1.464, 0.424, 0.627)   ← 人形尺寸 ✓
nodes=195, M-bone bones=28
```

**验证包围盒**：人体应该是 X（宽）0.4~0.6、Y（高）1.6~1.9、Z（深）0.25~0.4。
本项目 X 是 1.464（因为角色朝向让宽度落在 X 轴上），Y 只有 0.424 —— **说明累加还有残留问题**，
或者 `fpsmen` 根节点的世界位置与 `teans+0x38` 读到的玩家位置有偏差（实测差 3.3m）。

**下一步该做的**：用玩家真实世界坐标（`men + 0xEC` 的 ray.origin，或 `teans + 0x38`）做基准，
反推根节点应该在哪，校准整棵树的偏移。

---

## 完整骨架名（本游戏命名，供参考命名规律）

```
M-bone                   ← 根
├── M-bone Spine
│   ├── M-bone Spine1
│   │   ├── M-bone Neck
│   │   │   └── M-bone Head
│   │   ├── M-bone R Clavicle
│   │   │   └── M-bone R UpperArm
│   │   │       └── M-bone R Forearm
│   │   │           └── M-bone R Hand
│   │   │               ├── M-bone R Finger0/1/2
│   │   └── M-bone L Clavicle
│   │       └── M-bone L UpperArm
│   │           └── M-bone L Forearm
│   │               └── M-bone L Hand
│   │                   └── M-bone L Finger0/1/2
└── M-bone Pelvis
    ├── M-bone R Thigh → R Calf → R Foot → R Toe0
    └── M-bone L Thigh → L Calf → L Foot → L Toe0
```

**命名规律**：`M-bone` + 空格 + `部位`。这是 3ds Max Biped 风格命名。

---

## 备选方案：SkinnedMeshRenderer.bones

如果 `m_Bones` 能正确读到，这是**最标准**的做法（能精确知道哪些关节参与了蒙皮）。
但本项目实测运行时结构没对上（序列化布局 ≠ 运行时），最后走了 Transform 树。

**如果要做**：

```text
1. 从角色的某个渲染器 GameObject 出发
2. 遍历 m_Component(+0x1C)，找 +0x180 是合理骨骼数量的组件
3. 读它的骨骼数组（元素是对象引用 ID，需要按 ID 解析成 Transform）
4. 每个 bone 的 Transform → 沿 m_Father(+0x60) 上溯得到层级
```

**注意**：数组元素是 **4 字节对象引用 ID**，不是直接指针。需要一个"ID → 对象"的解析函数
（Unity 内部的对象表查询）。
