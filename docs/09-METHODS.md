# 方法总集（本项目实际用过的全部手段）

按"能干什么 → 怎么做 → 怎么验证"组织。换游戏时逐条对照，能省掉大量试错。

---

## M1. 解析 `/proc/<pid>/maps` 定位两个基础地址

**用途**：拿到 `meta_base`（metadata 基址）和"可以扫描的匿名可写段"。

```cpp
FILE* f = fopen("/proc/<pid>/maps", "r");
while (fgets(line, ...)) {
    sscanf(line, "%x-%x %4s", &begin, &end, perms);
    const char* name = 最后一个 '/' 之后的部分;

    if (name && strstr(name, "global-metadata.dat") && !meta_base)
        meta_base = begin;                       // ← 类名偏移的基准
    else if (!name && perms[0]=='r' && perms[1]=='w' && end-begin >= 0x4000)
        anon_rw_segs.push_back({begin, end});     // ← 类扫描范围
}
```

**为什么只扫匿名 rw 段**：托管堆、类元数据、静态字段都在这里；扫整个地址空间会慢十倍且更容易踩到不可读页。

---

## M2. 扫描堆定位类（klass）

**用途**：从"类名在 metadata 里的偏移"得到"类的运行时地址"。

**原理**：`Il2CppClass` 的 `+0x08` 是 `name` 指针，指向 `meta_base + 类名字符串偏移`。
所以堆里出现 `u32 == meta_base + 偏移` 的位置，往前 0x08 就是 klass。

```cpp
const uint32_t target = meta_base + name_offset;      // 例如 men 是 0x5C7B5

for (每个匿名 rw 段) {
    for (offset = 0; offset < seg_size; offset += 0x10000) {
        if (!read(seg + offset, buf, 0x10000)) {
            // 整块读失败 → 退化为 4KB 分页读
            for (page = 0; page < 0x10000; page += 0x1000) {
                read_or_read_raw(seg + offset + page, buf + page, 0x1000);
            }
        }
        for (i = 0; i + 4 <= got; i += 4) {
            uint32_t v; memcpy(&v, buf + i, 4);
            if (v != target) continue;

            uint32_t klass = seg + offset + i - 0x08;
            if (validate(klass)) return klass;
        }
    }
}
```

**两个必踩的坑**：
1. 整块读会失败 → 必须写 4KB 分页兜底
2. 命中会有多个 → 必须三重验证（见 M3）

---

## M3. 类验证三重条件

```cpp
bool validate(uint32_t klass) {
    // ① namespaze 必须为空或已知空串偏移
    uint32_t ns = read32(klass + 0x0C);
    if (ns != 0 && ns != meta_base + kEmptyStringOffset) return false;

    // ② parent 必须是 MonoBehaviour（或目标基类）
    uint32_t parent = read32(klass + 0x2C);
    if (!parent) return false;
    if (read32(parent + 0x08) != meta_base + kMonoBehaviourOffset) return false;

    // ③ static_fields 必须非 0
    if (!read32(klass + 0x5C)) return false;

    return true;
}
```

**只查名字 → 命中几十个 → 用错的那个 → 后面全错。** 这是本项目的实际教训（probe43 就因为验证太宽松定位到了别的类，`local_men` 完全错误）。

---

## M4. 静态字段 → 单例 → 数组（拿实体列表）

```cpp
uint32_t statics = read32(klass + 0x5C);          // static_fields
uint32_t main    = read32(statics + 0x08);        // 主单例
uint32_t array   = read32(main + 0x1CC);          // 实体数组
uint32_t length  = read32(array + 0x0C);          // ⚠️ 不可靠
uint32_t data    = array + 0x10;                  // 元素起点

for (i = 0; i < min(length, 256); ++i) {
    uint32_t entity = read32(data + i * 4);
    if (entity < 0x10000) continue;               // 空槽
    // 校验：entity 的 klass 可读
}
```

**长度不可靠**：实测同一对象上读出过 40/209/508/677/636/700。**只用它做上界，靠内容校验。**

---

## M5. managed → native

```cpp
uint32_t native = read32(managed + 0x08);
```

所有 Unity 托管对象（Component/Transform/GameObject）统一用这个偏移拿到原生对象。

---

## M6. 从 hierarchy 缓冲区读 TRS

```cpp
uint32_t hy    = read32(transform + 0x20);
int32_t  index = read32(transform + 0x24);
uint32_t entries = read32(hy + 0x10);

uint8_t entry[0x30];
read_raw(entries + index * 0x30, entry, 0x30);

float pos[3];   memcpy(pos,   entry + 0x00, 12);
float rot[4];   memcpy(rot,   entry + 0x10, 16);   // xyzw
float scale[3]; memcpy(scale, entry + 0x20, 12);
```

**验证**：`scale` 三个值应 ≈ 1.0，`rot` 应满足 x²+y²+z²+w² ≈ 1.0。这两条几乎不会碰巧成立。

---

## M7. 父链累加得到世界坐标（索引方式）

```cpp
float world[3] = {0,0,0};
int idx = targetIndex;
for (int depth = 0; depth < 128; ++depth) {
    if (idx < 0 || idx >= nodeCount) return false;
    读 entry(idx) → pos, rot, scale
    if (abs(rot 归一化 - 1) > 0.5) return false;      // 四元数校验

    // 先把已有 world 乘当前 scale，再用当前 rot 旋转
    float sv[3] = {world[0]*scale[0], world[1]*scale[1], world[2]*scale[2]};
    float r[3];  quatRotate(rot, sv, r);
    world[0] = pos[0] + r[0];
    world[1] = pos[1] + r[1];
    world[2] = pos[2] + r[2];

    idx = parent[idx];
    if (idx == -1) return true;
}
```

**这个写法只能得到"某一层的局部坐标"，做角色根位置够用，做骨架不够**（见 M8/M9）。

---

## M8. 走 Transform 指针树（children / father）

```cpp
// 子节点：Transform + 0x50 是 vector，元素是 native 指针
uint32_t chd = read32(transform + 0x50);
uint32_t chc = read32(transform + 0x58);      // 容量
if (chd && chc > 0 && chc < 64) {
    for (i = 0; i < chc; ++i) {
        uint32_t child = read32(chd + i*4);
        if (child < 0x10000 || child == 0xABABABAB) continue;   // 过滤未初始化
        push(child);
    }
}

// 父节点：Transform + 0x60
uint32_t father = read32(transform + 0x60);
```

**这是真正可靠的层级**（不依赖场景共享表的索引）。

**哨兵值**：未初始化的堆常见 `0xABABABAB`、`0xDDDDDDDD`、`0xCDCDCDCD`，必须过滤。

---

## M9. 用 GameObject 名字识别节点（最可靠）

```cpp
uint32_t go = read32(transform + 0x1C);       // Component.m_GameObject
uint32_t sp = read32(go + 0x48);              // GameObject.m_Name
char name[64]; read_raw(sp, name, 63);        // 直接是 C 字符串
```

**这是本项目最有价值的发现。** 名字不随索引漂移、不随对局变化，比什么都稳。

用途：
- 判断节点身份（`fpsmen` = 玩家根、`M-bone*` = 骨骼）
- 过滤干扰节点（`Up`/`Down`/`sbs123` 这种辅助节点）
- 确认"这个 GameObject 是不是模型"（`斯沃特GR(Clone)`）

---

## M10. 解析 GameObject 的组件数组

```cpp
uint32_t cdata = read32(go + 0x1C);           // vector 数据指针
uint32_t csize = read32(go + 0x20);           // 有效数量

for (i = 0; i < csize; ++i) {
    uint32_t id  = read32(cdata + i*8);       // 步长 8
    uint32_t nat = read32(cdata + i*8 + 4);   // 指针在 +4
    if (nat < 0x10000) continue;
    // nat 是组件的 native 对象
}
```

**两个坑**：
- 步长是 **8**，不是 4
- 指针在 **+4**，不是 +0
- `csize` 可能是容量（38/51），实际有效条目可能只有 7 个，后面是 `0xABABABAB`

---

## M11. 字段差分法（找"某个语义"对应的字段）

**用途**：找"阵营/队伍/血量"这类语义字段，但只有字段偏移列表，不知道哪个是哪个。

**做法**：

```text
1. 取 N 个实体（本地玩家 + 多个敌人）
2. 对每个实体，读取 0x00~0x160 每 4 字节的值
3. 打印成表格，一行一个字段，一列一个实体
4. 人工找规律：
   - 本地玩家和敌人不同的 → 可能是 team/faction
   - 数值在 0~100 且变化 → 可能是 hp
   - 值域很小（0~5）→ 可能是状态枚举
```

**实测**：本项目用这个方法找到候选 `0x054 / 0x098 / 0x138 / 0x13C / 0x140`。
**但差分只给出候选，不给出语义** —— 需要用行为验证（比如让玩家换阵营再对比）。

---

## M12. 探针开发流程（每轮一个 probe）

**这是本项目效率最高的工程手段。**

```text
1. 写 probeN.cpp（单文件，main 直接跑，不做 UI）
2. 加进 CMakeLists.txt（每个 probe 一个 add_executable）
3. cmake --build
4. adb push 到 /data/local/tmp/
5. adb shell 'su -c "sh runN.sh"'   （runN.sh 里是 chmod + 执行 + $(pidof ...)）
6. 看输出，定位一个具体问题
```

**为什么比"在 ESP 里加调试输出"好**：
- 探针可以一次跑几秒、打印几百行
- 不用重启 ESP（不会打断用户玩游戏）
- 每个 probe 都是一个可复现的实验记录

**本项目共写了 59 个探针，每个解决一个具体疑点。**

---

## M13. 包围盒验证法（判断数据源对不对）

**任何"点集"拿到手，第一件事算包围盒，对照常识：**

| 对象 | 合理尺寸（米） |
|---|---|
| 人形骨架 | X 0.4~0.7、Y 1.6~1.9、Z 0.25~0.4 |
| 单帧位置抖动 | < 0.1 |
| 整张地图 | 几十~几百 |

**实测应用**：

```
0.52 × 0.90 × 0.97   → 不是人形（太小）→ 是挂点集合
4.01 × 61.74 × 5.43  → 是整张地图 → 数据源选错了
0.139 × 0.040 × 0.060 → 缩放没累积
1.464 × 0.424 × 0.627 → 接近人形，但 Y 偏小 → 旋转/根位置还有问题
```

**这一步能在 1 分钟内判定"数据源对不对"，比调参数快 100 倍。**

---

## M14. 4KB 分页读取（内存读取的必备工具）

```cpp
bool readPages(uintptr_t addr, void* buf, size_t size) {
    auto* p = (uint8_t*)buf;
    while (size) {
        size_t chunk = std::min(size, size_t{4096} - (addr & 0xFFFu));
        if (!driver->read_raw(addr, p, chunk)) return false;
        addr += chunk; p += chunk; size -= chunk;
    }
    return true;
}
```

**不写这个的后果**：`read(addr, buf, 0x30)` 跨页边界就失败，但同一地址分两次读成功。排查顺序会和实际因果完全错位。

---

## M15. 自记录法（替代"探针采样窗口"）

**问题**：探针跑 30 秒采样，"字段有没有变化" —— 结果全零，误判字段无用。

**真实原因**：手机放着不动，视角/位置根本没变。

**正确做法**：**在已经跑起来的 ESP 里记录**，把候选字段每帧写进日志文件。

```cpp
// 在渲染循环里
if (g_debug_record && frame % 10 == 0) {
    fprintf(log, "%.2f %.2f %.2f | %.2f %.2f %.2f\n",
            field_a[0], field_a[1], field_a[2],
            field_b[0], field_b[1], field_b[2]);
}
```

**然后让用户正常玩游戏**，之后看日志哪些字段在跟着动。

---

## M16. IDA MCP 查原生偏移

**详情见 [07-IDA-MCP.md](07-IDA-MCP.md)。核心流程：**

```text
1. 找到字段名字符串（如 "m_Bones"）
2. xrefs_to 那个字符串地址 → 得到引用它的函数
3. decompile 那个函数 → 读 sub_575508(a2, "m_Bones", "vector", a1 + 0x178, 0)
4. a1 + 0x178 就是偏移
```

**关键判断**：如果**两个方向**（写/读）的函数用**同一组偏移**，那这是**序列化布局**，不能直接用于运行时对象。

---

## M17. 运行时 vs 序列化布局的区分方法

| 判据 | 序列化布局 | 运行时布局 |
|---|---|---|
| 两个方向 Transfer 用同一组偏移 | ✅ 是 | — |
| 偏移处读到 `0xABABABAB` / float 1.0 | ✅ 是 | — |
| 构造函数里被清零 | — | ✅ 是 |
| 渲染路径里被读取 | — | ✅ 是 |

**找到运行时布局的途径**：
1. 构造函数（看它给哪些偏移填了值）
2. 消费该字段的函数（如渲染循环读 bones）
3. vtable 里的实现函数

---

## M18. 部署验证清单（每次必须走完）

```powershell
# 1. 构建（必须有 link 成功）
cmake --build build
#    看到 [N/N] Linking CXX executable start.sh

# 2. 推送（必须有 1 file pushed）
adb push build/start.sh /data/local/tmp/xxx/start.sh

# 3. 重启（必须看到新 pid）
adb shell 'su -c "sh /data/local/tmp/redeploy.sh"'
#    看到 === esp pid === <新数字>

# 4. 验活（status 文件内容必须在变）
adb shell 'su -c "cat /data/local/tmp/xxx_status.txt"'
```

**第 4 步失败 = 进程根本没起来，不要再调算法。**

---

## M19. 症状 → 原因 快速对照

| 症状 | 优先怀疑 | 一秒钟验证方法 |
|---|---|---|
| 框飞出去 | focal 用错轴 / 相机位置是局部坐标 | 打印 focal 和相机世界坐标 |
| 骨架很小 | 缩放没累积 | 打印每层 scale |
| 骨架趴着 | 旋转没累积 | 打印头/骨盆世界坐标，看哪个轴差最小 |
| 骨架是柱子 | 数据源是场景级共享表 | 打印节点数、根数、包围盒 |
| 关键字段是 0xABABABAB | 用了序列化偏移 | 换数据源 |
| 数组越界 | 用了容量当长度 | 加内容校验 |
| 采样全零 | 用户没操作 | 改自记录法 |
| 改了没生效 | 时间戳没更新 | touch 源文件 |
| 类定位失败 | 验证太宽松/太严格 | 打印候选数量和各自名字 |
