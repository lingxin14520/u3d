# IL2CPP 类定位与验证

---

## 一、原理

IL2CPP 把一个类的**名字字符串**存在 `global-metadata.dat` 里。
运行时 `Il2CppClass` 结构体的 `+0x08` 字段指向那个字符串。

所以：**堆里出现 `u32 == (meta_base + 类名字符串偏移)` 的位置，往前 0x08 就是 klass。**

```text
metadata 文件里:
  偏移 0x5C7B5 处是 "men\0"

运行时堆里:
  <klass + 0x08> = meta_base + 0x5C7B5
  所以读到一个 u32 == meta_base + 0x5C7B5 的地址 hit
  klass = hit - 0x08
```

**为什么不用 `Il2CppClass` 的注册表**：那需要知道 `il2cpp_domain_get_assemblies` 的内部结构，
而且不同版本差异大。堆扫描虽然暴力，但对版本不敏感。

---

## 二、Il2CppClass 关键字段

```c
+0x08 = name              // 指向 metadata 里的类名字符串
+0x0C = namespaze         // 命名空间字符串指针（空命名空间 = 空串偏移）
+0x14 = byval_arg bits
+0x2C = parent            // 父类的 Il2CppClass*
+0x3C = element_class
+0x40 = fields            // 字段表
+0x5C = static_fields     // 静态字段区
```

---

## 三、扫描实现

```cpp
uintptr_t find_class(uint32_t name_offset) {
    const uint32_t target = meta_base + name_offset;

    for (每个 rw 匿名段 seg) {
        for (uintptr_t o = 0; o < seg.size(); o += 0x10000) {
            size_t want = min(0x10000, seg.size - o);

            if (!read(seg.begin + o, buf, want)) {
                // 整块失败 → 4KB 分页兜底（关键！）
                for (uintptr_t p = 0; p < want; p += 0x1000) {
                    size_t w = min(0x1000, want - p);
                    if (!read(seg.begin+o+p, buf+p, w) &&
                        !read_raw(seg.begin+o+p, buf+p, w)) continue;
                    for (i = 0; i + 4 <= w; i += 4) {
                        if (*(uint32_t*)(buf+p+i) != target) continue;
                        uintptr_t k = try_validate(seg.begin+o+p+i - 0x08);
                        if (k) return k;
                    }
                }
                continue;
            }

            for (i = 0; i + 4 <= want; i += 4) {
                if (*(uint32_t*)(buf+i) != target) continue;
                uintptr_t k = try_validate(seg.begin+o+i - 0x08);
                if (k) return k;
            }
        }
    }
    return 0;
}
```

**必须写 4KB 分页兜底。** 本项目 probe46 就是因为缺这个，类定位返回 0，
白排查了一轮（以为是游戏进程挂了）。

---

## 四、三重验证（一个都不能省）

```cpp
uintptr_t try_validate(uintptr_t klass) {
    // ① namespaze：必须为空 或 已知空串偏移
    uint32_t ns = read32(klass + 0x0C);
    if (ns != 0 && ns != meta_base + kEmptyStringOffset) return 0;

    // ② parent：名字必须是 MonoBehaviour（或目标基类）
    uint32_t parent = read32(klass + 0x2C);
    if (!parent) return 0;
    if (read32(parent + 0x08) != meta_base + kMonoBehaviourOffset) return 0;

    // ③ static_fields：必须非 0
    if (!read32(klass + 0x5C)) return 0;

    return klass;
}
```

### 为什么必须三条

| 只查 | 命中数 | 后果 |
|---|---|---|
| 只查名字 | 几十个 | 用错的那个，后面全错 |
| 名字 + parent | 几个 | 可能还是错 |
| **三条全过** | **1 个** | 正确 |

**本项目实测**：`men` 类的 `name_offset = 0x5C7B5`，三重验证后唯一命中。

**踩坑**：probe43 里只验证了 `parent name >= meta_base`（非空），
结果定位到错误的类，`local_men` 完全无效，后续全部失败。

---

## 五、常见的类名偏移（本项目）

```
men            0x5C7B5
uidm           0x5E567
MonoBehaviour  0x4826B
Transform      0x21715
GameObject     0x44C6A
Camera         0x41C3D
（空串）       0x1D1DD
```

**这些换游戏就失效。** 正确做法是用 Il2CppDumper 生成 `dump.cs`，
然后在 `global-metadata.dat` 里搜字符串拿偏移。

---

## 六、从 klass 到数据

### 静态字段

```cpp
uint32_t statics = read32(klass + 0x5C);
uint32_t value   = read32(statics + <字段偏移>);
```

静态字段偏移来自 `dump.cs` 里该类的 `static` 字段顺序（每个 4 字节，按 IL2CPP 布局）。

### 实例字段

```cpp
// managed 实例地址 + dump.cs 里的字段偏移
uint32_t hp = read32(entity + 0x0C);
```

### 从 managed 到 native

```cpp
uint32_t native = read32(managed + 0x08);
```

**这是 Unity 托管包装 → 原生对象的统一入口**，所有 Component/Transform/GameObject 都适用。

---

## 七、验证清单

```text
✅ 命中数 = 1（如果是几十个，验证条件太松）
✅ namespaze 合理
✅ parent 的名字能解出来且是期望的基类
✅ static_fields 非 0
✅ 从 static_fields 读出来的单例指针在合法区间（0x70000000~0xBFFFFFFF）
✅ 单例里某个已知字段（如实体数组）指向的数组 length 合理
✅ 数组里第一个元素能读出合理的 hp（0~100）
```

**任何一步不过就停下来修，不要往下走。** 带着错的 klass 往下做，所有症状都会伪装成"别的问题"。
