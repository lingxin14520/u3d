# 探针源码（可复用模板）

每个探针是**一个独立可执行程序**，跑在设备上，用内核驱动读目标进程内存。
它们只打印诊断信息，不修改任何东西。

> 这些是**真实使用过的代码**，保留了当时的注释和踩坑痕迹。
> 依赖一个 `enkernel_kernel.h`（封装驱动读内存的接口）：`driver->read()` / `driver->read_raw()` /
> `driver->initialize(pid)`。换驱动只需改这一层。

---

## 编译与运行模板

```cmake
# CMakeLists.txt
add_executable(probeNN probeNN.cpp)
target_link_libraries(probeNN log)
```

```sh
# runNN.sh
#!/system/bin/sh
chmod 755 /data/local/tmp/probeNN
/data/local/tmp/probeNN $(pidof <package>)
```

```powershell
cmake --build build
adb push build/probeNN /data/local/tmp/probeNN
adb push runNN.sh /data/local/tmp/runNN.sh
adb shell 'su -c "sh /data/local/tmp/runNN.sh"'
```

---

## 这 7 个探针分别解决什么

| 探针 | 它当时要回答的问题 | 结论 |
|---|---|---|
| **probe45** | `teans` 的子树到底是不是一个角色？ | ❌ 不是。700 节点 / 12 个根 / 最大子树 y 跨度 61.7 米 = 整张地图 |
| **probe47** | hierarchy 的 +0x18/+0x1C/+0x20 三个数组是什么？ | `+0x1C` 是 native Transform 指针表；`+0x18` 值域 1~500 但不是 metadata 字符串索引（实测 476→无关字符串） |
| **probe50** | `m_Children` 的元素是 managed 指针还是 native 指针？ | ✅ **native 指针**，步长 4；未初始化区是 `0xABABABAB` |
| **probe55** | 遍历出来的 172 个节点到底是什么？ | ✅ 读 GameObject 名字(+0x48) 后真相大白：`fpsmen` / `斯沃特GR(Clone)` / `Scene Root` / `M-bone*` / `Up` / `Down` |
| **probe56** | 层级条目里 position 在哪个偏移？ | ✅ `+0x00 pos / +0x10 rot(quat) / +0x20 scale`，用"四元数归一化 + scale≈1"验证 |
| **probe58** | 世界坐标怎么算才对？ | ✅ **累积旋转 + 累积缩放**。修完包围盒从 0.139m 变成 1.464m |
| **probe59** | 骨架趴着是谁的锅？ | ✅ 链上一堆旋转（180°Y + 两层 -90°X），我的累加只用了父节点 local 旋转，丢了这些旋转 |

---

## probe59 的输出（诊断旋转问题的范式）

```
chain= 0 fpsmen          localQ=( 0.000, 1.000, 0.000,-0.000) worldQ=(0,0,0,1)
chain= 1 zrw             localQ=( 0.000, 0.000, 0.000, 1.000)
chain= 2 斯沃特GR(Clone) localQ=(-0.707, 0.000, 0.000, 0.707) scl=10.50
chain= 3 smdimport       localQ=(-0.707, 0.000, 0.000, 0.707)
chain= 3 Scene Root      localQ=(-0.000,-0.707, 0.707,-0.000)
chain= 4 M-bone          localQ=( 0.486,-0.117,-0.847, 0.178)
chain= 6 M-bone Pelvis   localQ=( 0.500, 0.500,-0.500, 0.500)
```

**一眼就看出**：
- `fpsmen` 有 180° 绕 Y
- `斯沃特GR` 有 -90° 绕 X，且有 **scale 10.50**
- `smdimport` 又一个 -90° 绕 X

**所以**：位置累加必须用**累积**旋转和**累积**缩放，用 local 的必错。

---

## 探针写法建议

1. **一个探针只回答一个问题**。混着查会让输出难读、结论难定位。
2. **打印原始字节**比打印解析结果有用。解析错了的时候，原始字节还能看出问题。
3. **算包围盒**。任何点集拿到手先算 extents，对照常识（人形 1.7m、地图几十米）。
4. **加边界保护**。`idx >= 0 && idx < count`、指针 `> 0x10000`、`!= 0xABABABAB`。
5. **探针和 ESP 分开**。探针改了不影响正在跑的 ESP，用户可以一边玩一边被探。

---

## 通用前置代码（每个探针都有）

```cpp
// 1. 解析 maps
struct Seg { uintptr_t begin, end; };
std::vector<Seg> anon_rw_segs;
uintptr_t meta_base = 0;

FILE* f = fopen("/proc/<pid>/maps", "r");
while (fgets(line, ...)) {
    sscanf(line, "%x-%x %4s", &b, &e, perms);
    const char* name = 最后一个 '/';
    if (name && strstr(name, "global-metadata.dat")) meta_base = b;
    else if (!name && perms[0]=='r' && perms[1]=='w' && e-b >= 0x4000)
        anon_rw_segs.push_back({b, e});
}

// 2. 定位类（带 4KB 分页兜底 + 三重验证）
uintptr_t find_class(uint32_t name_offset);

// 3. 拿实体
uint32_t statics = read32(klass + 0x5C);
uint32_t local   = read32(statics + 0x00);   // 本地玩家
```

**这段代码每个探针都重复了一遍**，因为独立可执行最省事（不用建库、不用同步）。
