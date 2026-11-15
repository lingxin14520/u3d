# u3d —— Unity IL2CPP 逆向知识库

给"下一个游戏"用的速查手册。这里不放某个游戏的成品偏移表，只放**可复用的结构、流程、以及真正花掉时间的弯路**。

> 一句话结论：Unity 逆向里 80% 的时间不是花在"找不到数据"，而是花在**用错的数据源算出了看起来对、实际错的结果**，然后花几十轮去调投影、调偏移、调线宽。

---

## 仓库结构

| 文件 | 内容 | 什么时候看 |
|---|---|---|
| [docs/00-QUICKSTART.md](docs/00-QUICKSTART.md) | 新游戏 30 分钟标准流程 | **拿到新目标第一件事** |
| [docs/01-ENVIRONMENT.md](docs/01-ENVIRONMENT.md) | 环境：IDA MCP / adb / 驱动 / NDK | 开工前 |
| [docs/02-CLASS-RESOLUTION.md](docs/02-CLASS-RESOLUTION.md) | IL2CPP 类定位与验证 | 找静态字段 |
| [docs/03-UNITY-STRUCTS.md](docs/03-UNITY-STRUCTS.md) | **Unity 原生结构偏移（横跨项目可用）** | 每次都要查 |
| [docs/04-CAMERA-PROJECTION.md](docs/04-CAMERA-PROJECTION.md) | 相机世界变换 + 屏幕投影 | 画任何东西之前 |
| [docs/05-SKELETON.md](docs/05-SKELETON.md) | **骨骼提取的完整正确路径** | 画骨骼 |
| [docs/06-PITFALLS.md](docs/06-PITFALLS.md) | **★★ 弯路清单一览（本仓库核心）** | 卡住时立刻翻 |
| [docs/07-IDA-MCP.md](docs/07-IDA-MCP.md) | 用 IDA 的 MCP 接口直接查偏移 | 需要原生偏移时 |
| [docs/08-TOOLCHAIN.md](docs/08-TOOLCHAIN.md) | 构建、部署、热更新 | 收尾 |
| [probes/](probes/) | 精选探针源码（C++，跑在设备上） | 抄模板 |

---

## 最短路径（TL;DR）

```text
1. 确认目标进程结构
   /proc/<pid>/maps → 找 global-metadata.dat（拿 meta_base）
                    → 找大块匿名 rw 段（类扫描范围）

2. 定位一个"能用的锚点类"
   扫描堆里 u32 == meta_base + <类名字符串偏移>
   命中地址 - 0x08 = klass
   验证：namespaze / parent=="MonoBehaviour" / static_fields 三个都要过

3. 拿相机（一切绘制的前提）
   men → 找到某个 Transform 字段 → managed+0x08 = native
   native+0x20 = hierarchy, native+0x24 = node index
   hierarchy+0x10 = entries，entry = entries + 0x30*index
   entry+0x00 pos / +0x10 rot(quat) / +0x20 scale
   沿 Transform+0x60(m_Father) 上溯累加 → 世界变换

4. 投影（两个必须记住的点）
   focal = screenH × 0.5 / tan(fov/2)     ← 屏幕【高】，不是宽
   sx = cx + offx + (x/z)*focal
   sy = cy + offy - (y/z)*focal

5. 实体列表
   静态类 → 主单例 → 数组（length 在 +0x0C，data 在 +0x10）
   数组 length 字段经常不可靠，务必用"有效元素"校验

6. 骨骼（如果要做）
   GameObject 名字(GO+0x48) 是最可靠的节点身份
   Transform 树走 m_Children(+0x50)，父子是 native 指针
   世界坐标 = 父.world + rotate(父.累积旋转, local × 父.累积缩放)
   ↑ 累积旋转 + 累积缩放，两个都不能省
```

---

## 三条铁律

### 1. 先确认数据源，再调参数

如果画出来的东西"位置不太对"，**不要调 offx/offy**。先验证数据源：

- 这个坐标是局部的还是世界的？
- 是这一帧的还是缓存的？
- 是所有实体共用一张表，还是每个实体独立的？

本项目的教训：骨架"趴着"不是投影问题，是**旋转没有沿层级累积**；骨架"很小"不是偏移问题，是**模型有 10.5 倍缩放没累积**。这两次都白调了很多参数。

### 2. 序列化布局 ≠ 运行时布局

Unity 的 `Transfer` 函数（反编译里能看到 `sub_XXXX(a2, "m_Bones", "vector", a1 + 0x178, 0)` 这种）操作的是**序列化数据块**，不是运行时 C++ 对象。

同一组偏移在两个方向的 Transfer 函数里都出现，就说明它是资源布局。**按它去读运行时对象，会得到未初始化堆标记（0xABABABAB）或 float 1.0。**

### 3. 名字比索引可靠

场景层级表（hierarchy）是**全局共享**的，节点数会随对局变化（本项目实测 232 → 700），索引会漂移。

**游戏对象的名字（GameObject + 0x48，C 字符串指针）不会漂。** 用名字匹配（`M-bone`、`Head`、`Pelvis`）比按索引猜稳得多。

---

## 本项目实测数据（作为参照）

- 目标：Android 32 位、Unity 2018.2.4f1、IL2CPP
- 类定位：堆扫描 `meta_base + 类名偏移`，命中 - 0x08
- 相机：`men + 0xD4` 的 native → hierarchy → 父链累加
- 骨骼：`teans`(fpsmen) → children 树 → 过滤 `M-bone*` → 28 根骨骼
- 骨架包围盒：1.464 × 0.424 × 0.627 米（人形 ✓）
- 模型缩放：`斯沃特GR(Clone)` 的 scale = 10.5（必须累积）

---

## 这个仓库不包含什么

- 不包含任何可运行的成品外挂/ESP 源码
- 不包含目标游戏的具体偏移表（那些换游戏就失效，且容易过时）
- 不包含绕过反作弊的内容

它只包含**方法、结构、弯路**——这些换个游戏仍然成立。
