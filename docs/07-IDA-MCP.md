# 用 IDA 的 MCP 接口直接查偏移

比"人肉在 IDA 里点"快十倍的路径。**本项目所有 Unity 原生结构偏移都是这么拿到的。**

---

## 前提

IDA 里已经加载目标 `.so`（本项目是 `libunity.so` 和 `libil2cpp.so`），并且装了 ida-mcp 插件。

实例注册信息在：

```
C:\Users\<user>\.ida-mcp\instances.json
```

内容大致：

```json
{
  "instances": {
    "x5m7": {
      "pid": 30444, "host": "127.0.0.1", "port": 11347,
      "binary_name": "libil2cpp.so",
      "idb_path": "...\\libil2cpp.so.i64",
      "arch": "ARM-32"
    },
    "bsjq": {
      "pid": 50816, "host": "127.0.0.1", "port": 2609,
      "binary_name": "libunity.so",
      "idb_path": "...\\libunity.i64",
      "arch": "ARM-32"
    }
  },
  "active_instance": "x5m7"
}
```

**每个实例一个 HTTP 端口**，用 MCP over HTTP 调。

---

## 调用方式

```powershell
function Invoke-IdaMcp($port, $method, $params) {
  $body = @{ jsonrpc="2.0"; id=1; method=$method; params=$params } |
          ConvertTo-Json -Depth 10 -Compress
  (Invoke-WebRequest -Uri "http://127.0.0.1:$port/mcp" -Method POST `
     -Body $body -ContentType "application/json" -TimeoutSec 300 -UseBasicParsing).Content
}

# 探活
Invoke-IdaMcp 2609 "tools/call" @{ name="server_health"; arguments=@{} }
# → {"status":"ok","idb_path":"...","hexrays_ready":true,"strings_cache_size":27378}
```

**端点**：`POST http://127.0.0.1:<port>/mcp`

---

## 常用工具（共 57 个，这里只列关键的）

| 工具 | 用途 | 参数要点 |
|---|---|---|
| `py_eval` | **在 IDA 内跑 Python（最强）** | `{code: "..."}` |
| `decompile` | 反编译函数 | `{addr: "0x45A300"}` |
| `xrefs_to` | 谁引用了这个地址 | `{addrs: ["0xc58512"]}` ← **注意是 `addrs`** |
| `find_regex` | 搜字符串 | — |
| `func_query` | 按名字/大小筛函数 | `{queries: [...]}` |
| `get_bytes` / `get_int` | 直接读内存/数据 | — |
| `disasm` | 反汇编 | — |
| `analyze_function` | 一次拿函数全貌（反编译+callees+xrefs） | — |

### 参数名踩坑

- `xrefs_to` 的参数是 **`addrs`**（数组），不是 `addresses`
- `func_query` 的参数是 **`queries`**（数组）
- 报 `Invalid params: missing required parameters: ['addrs']` 就是参数名错了

---

## 标准流程：从字段名到偏移

### 第 1 步：找到字段名字符串

```python
# py_eval
import idautils
targets = ["m_Bones", "m_RootBone", "m_LocalPosition", "m_GameObject",
           "m_Component", "m_Children", "m_Father", "m_Name"]
res = {}
for s in idautils.Strings():
    v = str(s)
    if v in targets:
        res.setdefault(v, []).append(hex(s.ea))
print(res)
```

输出：

```
{'m_Avatar': ['0xc4438e'], 'm_GameObject': ['0xc45ca9','0xca1ca6'],
 'SkinnedMeshRenderer': ['0xc55f46'], 'm_Bones': ['0xc58512'],
 'm_RootBone': ['0xc5aec4'], 'm_LocalPosition': ['0xc42976'],
 'm_LocalRotation': ['0xc42959'], 'm_LocalScale': ['0xc42986'],
 'm_Children': ['0xc38106'], 'm_Father': ['0xc6c052'],
 'm_Component': ['0xc461e1']}
```

### 第 2 步：找谁引用了这个字符串

```powershell
Invoke-IdaMcp 2609 "tools/call" @{ name="xrefs_to"; arguments=@{ addrs=@("0xc58512") } }
```

输出（每个引用点 + 所属函数）：

```json
[{"addr":"0xc58512","xrefs":[
  {"addr":"0x416a74","type":"data","fn":{"addr":"0x416a74","name":"sub_4164CC"}},
  {"addr":"0x45a4fc","type":"data","fn":{"addr":"0x45a4fc","name":"sub_45A300"}},
  {"addr":"0x45ab44","type":"data","fn":{"addr":"0x45ab44","name":"sub_45A86C"}}
]}]
```

**注意**：同一个字符串被**两个函数**引用，通常一个是"写"、一个是"读" —— 这就是 Transfer 函数对。

### 第 3 步：反编译，读偏移

```powershell
Invoke-IdaMcp 2609 "tools/call" @{ name="decompile"; arguments=@{ addr="0x45A300" } }
```

输出里直接能看到：

```c
sub_575508(a2, "m_LocalRotation", "Quaternionf", a1 + 40, 0);
sub_575508(a2, "m_LocalPosition", "Vector3f", a1 + 56, 0);
sub_575508(a2, "m_LocalScale",    "Vector3f", a1 + 68, 0);
sub_575508(a2, "m_Bones",         "vector",    a1 + 376, 1);
sub_575508(a2, "m_RootBone",      "PPtr<Transform>", a1 + 392, 0);
sub_575508(a2, "m_Component",     "vector",    result + 28, 65);
sub_575508(a2, "m_GameObject",    "PPtr<GameObject>", result + 28, 65);
```

**`a1 + 40` → `+0x28`，`a1 + 376` → `+0x178`。** 直接换算即可。

---

## 判断"这是序列化布局还是运行时布局"

**关键判据**：

```text
同一个字段被两个函数引用（一个写方向、一个读方向），
且两个函数用【同一组偏移】
  → 这是序列化布局（资源文件格式）
  → 不能直接用于运行时对象
```

本项目实测：`sub_45A300`（写）和 `sub_45A86C`（读）都是 `a1 + 472 / +476 / +477 / +0x178`，
**所以 `SMR + 0x178 = m_Bones` 是资源布局，不是运行时**。按它读运行时对象得到 `0xABABABAB`。

**要找运行时布局，得找**：
- 构造函数（`sub_440AC0` 分配 `0x21C` 字节，看它初始化了哪些偏移）
- 消费该字段的函数（渲染循环里读 bones 的那个）

---

## 用 py_eval 做批量检查

```python
# 列出所有函数名里带某关键词的函数
import idautils, ida_funcs
targets = ["Skinned", "GetBone", "BoneTransform"]
out = {}
for ea in idautils.Functions():
    n = ida_funcs.get_func_name(ea) or ""
    for t in targets:
        if t in n:
            out.setdefault(t, []).append((hex(ea), n))
print(out)
# → {} 说明符号被 strip 了，只能靠字符串引用定位
```

```python
# 一次查多个字符串的 xref（比一次一次调用快）
import idautils, idc, ida_xref
def xrefs(ea):
    return [hex(x.frm) for x in idautils.XrefsTo(ea)]
for name in ["m_Bones", "m_RootBone"]:
    for s in idautils.Strings():
        if str(s) == name:
            print(name, hex(s.ea), xrefs(s.ea))
```

---

## 实战捷径

**如果不知道从哪下手**：

1. 先 `find_regex` 搜字段名前缀（`m_` 开头的一批）
2. 或者直接搜类名（`SkinnedMeshRenderer`、`Animator`、`Transform`）
3. 拿到字符串地址 → xrefs_to → decompile

**本项目实例**：

| 想拿的偏移 | 搜的字符串 | 找到的函数 | 结果 |
|---|---|---|---|
| Transform 的 TRS | `m_LocalPosition` | `sub_5CBC50` | `+0x28/+0x38/+0x44` |
| Transform 层级 | `m_Father` | `sub_5CBFAC` | `+0x50/+0x60` |
| Component→GO | `m_GameObject` | `sub_21B9E4` | `+0x1C` |
| GO 的组件表 | `m_Component` | `sub_21AD6C` | `+0x1C` |
| GO 名字 | `m_Component` 同函数附近 | `sub_220828` | `+0x48` |
| SMR bones | `m_Bones` | `sub_45A300`/`sub_45A86C` | `+0x178`（序列化） |
