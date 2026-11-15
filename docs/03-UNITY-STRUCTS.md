# Unity 原生结构偏移（跨项目可复用）

来自 `libunity.so` 反编译 + 实机验证。**32 位 ARM、Unity 2018.2.4f1**。
其他版本需要重新核对，但**结构关系和获取方法**是一样的。

> 重要前提：下面这些是从 **`Transfer` 函数（序列化）** 和 **运行时 getter** 两条路径分别得到的。
> **标 ✅ 的是运行时验证过的，标 ⚠️ 的是序列化布局，不能直接用于运行时对象。**

---

## Transform（Component 的子类）

```c
+0x1C = m_GameObject        // 继承自 Component，见下
+0x20 = 所属 hierarchy 对象  // 运行时字段
+0x24 = 在 hierarchy 里的节点索引 (int32)
+0x28 = m_LocalRotation      // Quaternion (x,y,z,w) ✅ 运行时验证
+0x38 = m_LocalPosition      // Vector3 ✅
+0x44 = m_LocalScale         // Vector3 ✅
+0x50 = m_Children           // vector，元素是 Transform 的【native 指针】✅
+0x58 = m_Children 容量
+0x60 = m_Father             // Transform native 指针 ✅
```

**Transform 是 Component，所以 `+0x1C` 直接就是 GameObject 指针**（实测非 0 即有效）。

### 层级缓冲区的读法（关键）

```c
hierarchy = read32(transform + 0x20)
index     = read32(transform + 0x24)
entries   = read32(hierarchy + 0x10)

entry     = entries + 0x30 * index
  +0x00..0x0B = position  (3 × float)
  +0x0C       = 填充
  +0x10..0x1F = rotation  (4 × float，xyzw)
  +0x20..0x2B = scale     (3 × float)
```

**注意**：这个缓冲区是**场景级共享**的，多个 Transform 共用同一个 `hierarchy`，靠 `index` 区分。
它**不是**某个角色的私有骨架。

---

## Component

```c
+0x1C = m_GameObject        // PPtr<GameObject>，运行时是直接指针 ✅
```

来源：`sub_21B9E4` 里 `sub_575508(a2, "m_GameObject", "PPtr<GameObject>", result + 28, 65)`。

---

## GameObject

```c
+0x1C = m_Component         // vector<ComponentPair> ✅ 实测
+0x20 = m_Component 有效数量
+0x48 = m_Name              // char*，直接是 C 字符串地址 ✅ 实测
```

### m_Component 的元素布局（实测踩过坑）

```
步长 = 8 字节
  +0x00 = 一个 id（小整数，如 0x27 / 0x05 / 0x11）
  +0x04 = 组件的【native 指针】
```

原始字节示例：

```
+0x000: 00000027 A7CA6DB0    ← (id=0x27, native=0xA7CA6DB0=Transform)
+0x008: 00000008 AB10C010
+0x010: 00000011 AB108350
+0x018: 00000005 AB10C390    ← (id=0x05, native=0xAB10C390=Animator)
```

**坑**：一开始按 4 字节步长、"元素是 managed 指针"去解析，全是垃圾。
正确是 **8 字节步长、指针在 +4、指向 native 对象**。

**坑 2**：`m_Component` 的容量可能是 38/51，但**有效条目可能只有 7 个**，后面是 `0xABABABAB`（未初始化堆）。必须逐条校验指针合法性。

### GameObject 名字（最可靠的节点身份）

```c
name_ptr = read32(gameObject + 0x48);   // char*
// 直接读字符串即可
```

这是本项目**最关键的发现**——比索引、比类名都稳。

---

## Animator

```c
+0x1C = m_GameObject        // 继承自 Component
+0xE4 = m_Avatar 引用
+0x2D1 = m_HasTransformHierarchy
```

**实测**：`Animator` 所在的 GameObject 往往是**控制器空对象**，只有 7 个组件，不含渲染器。**不要指望从这里直接拿模型。**

---

## SkinnedMeshRenderer ⚠️

> **下面这些是 `Transfer` 函数的偏移（序列化布局），不是运行时布局。**
> 按它们读运行时对象会得到 `0xABABABAB`。

```c
+0x170 = m_Mesh            (PPtr<Mesh>)
+0x178 = m_Bones           (vector)        ⚠️ 序列化
+0x17C = 分配器相关字段（构造时初始化为 70）
+0x180 = 骨骼条目数        （sub_45ADD0 写入，sub_43EF40 读取）
+0x184 = 容量和标志（低 31 位容量）
+0x188 = m_RootBone        (PPtr<Transform>)
+0x1B0 = m_BlendShapeWeights
+0x1C0 = m_AABB
+0x1D8 = m_Quality
```

**证据**：写方向 `sub_45A300` 和读方向 `sub_45A86C` 用**同一组偏移** → 说明这是资源格式。

`sub_440AC0` 分配 `0x21C` 字节并装 vtable，说明运行时对象**至少有这么长**，但字段位置需要另找。

---

## Hierarchy 对象

```c
+0x08 = 1136 常量
+0x0C = 节点数（动态增长：实测 232 → 700）
+0x10 = entries 指针（每节点 0x30 字节）
+0x14 = parents 指针（int32 索引数组）
+0x18 = 一个 u32 数组      // 实测值域 1~500，像索引/标记，非名字
+0x1C = native 指针数组    // 元素是 Transform native 指针 ✅
+0x20 = 全 0xFFFFFFFF 的数组（-1 标记）
+0x24 = -1
+0x28 = 4
```

实测三个附加数组地址间距 `0x11C0 = 1136 × 4`，说明是三个**容量 1136 的 u32 数组**。

`+0x18` 的值曾被怀疑是 metadata 字符串索引，**实测否定**（索引 476 → "Channel {0} is not securable..."，无关字符串）。

---

## 类对象（Il2CppClass）

```c
+0x08 = name              // 指向 metadata 里的类名字符串
+0x0C = namespaze
+0x14 = byval_arg bits
+0x2C = parent class
+0x3C = element_class
+0x40 = fields
+0x5C = static_fields
```

**类定位的三重验证**（缺一不可）：

1. `namespaze == 0` 或等于已知空串偏移
2. `parent` 的 `name` == `MonoBehaviour` 的偏移
3. `static_fields != 0`

---

## 托管数组

```c
+0x00 = klass
+0x0C = length        // ⚠️ 不可靠，只用于上界保护
+0x10 = data 起点
```

元素步长按类型定（指针 4、float 4、结构体 N）。

**实测教训**：这个 length 在同一对象上读出过 40 / 209 / 508 / 677 / 636 / 700。**必须靠内容校验判断真实长度。**

---

## 托管对象 → 原生对象

```c
native = read32(managed + 0x08);    // 统一入口
```

---

## 快速自查：这些偏移对不对

拿到一个新游戏，用下面几条快速验证（不用全链路）：

```text
1. Transform + 0x1C 读出来应该是一个合理指针（0x70000000~0xBFFFFFFF 区间）
2. 那个指针 + 0x48 读出来应该是可打印字符串（这才是 GameObject 名字）
3. Transform + 0x60 应该是 0（根）或合法指针
4. Transform + 0x50 应该是指针，其 +0x58 是 0~64 的小整数
5. entry 的 +0x20 三个 float 应该都 ≈ 1.0（scale）
6. entry 的 +0x10 四个 float 应该满足 x²+y²+z²+w² ≈ 1.0（四元数）
```

**第 5、6 条是最强的验证**——四元数归一化和 scale≈1 几乎不可能碰巧成立。
