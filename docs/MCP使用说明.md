# August MCP 使用说明

> 把 August 变成**AI 可以操作的宿主**。AI 能看你的工程、改音符、调推子、导出 WAV。
> 面向两类读者：① 想接进 Claude Desktop / 其它 MCP 客户端的人；② 想自己写脚本调的人。
>
> **第 66 轮新增（更省事的路）**：不想装外部客户端，就直接点顶栏常驻的 **「AI 助手」** ——
> 程序内聊天，模型通过同一套工具直接改当前工程。详见《使用说明书》**§2A**
> （顶栏常驻「使用说明」按钮 / `Ctrl+H` 随时能打开）。

---

## 0. 最快上手（**不用看下面的文档**）

1. 顶栏点 **「设置」** → 最后一个 **「MCP」** 栏目；
2. 勾上 **「启用本机 MCP 服务（127.0.0.1）」**，端口填你想要的（例如 1313），改完立即生效；
3. 点 **「复制配置」** → JSON 已进剪贴板，粘到你的 AI 客户端配置里；
4. 想让 AI 连接当前正在编辑的工程，就点 **「MCP 说明」** 看 TCP 接法。

想了解能做什么，点旁边的 **「打开使用说明」**（就是本文件，在程序内打开；
第 66 轮修好了"窗口建出来却没挂到桌面 → 看不见"的问题）。

> 复制出来的配置里，**工程路径是真实的当前工程**；如果还没存过盘，会是占位值
> `D:\work\song.jhost` —— 先 Ctrl+S 保存，再复制一次。

---

## 1. 两种用法，先选一个

| | **一次性进程（stdio）** | **连正在运行的宿主（TCP）** |
|---|---|---|
| 启动 | `August.exe --mcp 工程.jhost` | August 界面里：设置 → MCP → 勾选「启用本机 MCP 服务」 |
| 传输 | stdin/stdout，一行一条 JSON-RPC | 本机 TCP `127.0.0.1:8723` |
| 音频设备 | **不开**（听不到声） | **开着**（边写边听，电平是活的） |
| 能导出 WAV | ✅（离线渲染） | ✅ |
| 适合 | 批处理、脚本、CI、"给我编 8 小节并导出" | 实时改你眼前这份工程、看电平、调混音 |
| 换工程 | ✅ `project_load` | ❌ 禁止（要换请走界面） |

**不知道选哪个就选 TCP**：打开界面 → 设置 → 勾上开关 → 关掉设置窗口即生效。

---

## 1B. 第三方插件预设：让 AI 先挑音色，再调参数

AI 加完 VST3 乐器或效果器后，**优先用插件自带预设**，比逐个旋钮猜参数快得多也稳得多：

1. `plugin_get_presets`（给 `track_id` / `node_id`）→ 列出插件自带的 program 名字和下标；
2. `plugin_load_preset`（`preset_index` 或 `preset_name`）→ 一键切到现成音色，自动写回工程；
3. 还差一点意思，再用 `plugin_get_params` / `plugin_set_param` 微调。

如果 `plugin_get_presets` 返回 `total<=1`，说明这个插件没暴露预设（很多合成器把音色放在自己的界面里），
别反复试，直接走第 3 步。`plugin_add_to_track` 的返回提示也会主动告诉 AI 走这条路。

---

## 2. 客户端配置

### 2.1 stdio（一次性进程）

```json
{
  "mcpServers": {
    "august": {
      "command": "C:\\path\\to\\August\\build\\August_artefacts\\Debug\\August.exe",
      "args": ["--mcp", "D:\\work\\song.jhost"]
    }
  }
}
```

- `args` 里的工程路径**可以省略**（空工程开工）；
- 路径还不存在但以 `.jhost` 结尾 → 当作**保存目标**（第一次 `project_save` 时创建）；
- 客户端关闭管道 → 进程自己退出。

### 2.2 TCP（连正在运行的宿主）

先在 August 界面里打开开关（设置 → 常规 → 「允许本机 AI 客户端连接（127.0.0.1）」，
端口默认 8723 可调），关掉设置窗口即生效。然后按你客户端的方式连 `127.0.0.1:8723`。

> ⚠️ 当前是**裸 TCP 上一行一条 JSON-RPC**，不是 HTTP/SSE。
> 要求 HTTP 传输的客户端需要我再套一层适配（协议层不用改）。
>
> 端口在宿主「MCP」设置里可改；用户实际常用的就是 **1313**（下面的自助说明里也写了这个例子）。

---

## 2B. 给「连上 1313 的别的 Agent」的自助入口（第 166 轮）

外部 Agent 连上 TCP 后，握手响应里的 `instructions` 会直接告诉它：

1. 先发 `initialize`，再发 `notifications/initialized`（通知不回包）；
2. **第一次连接先调 `server_help` 工具**；
3. 用 `project_get_summary` / `project_list_tracks` 查真实 id，再调写工具，最后 `project_save`。

`server_help`（只读）返回：

| 字段 | 内容 |
|---|---|
| `transport` | TCP = 裸 TCP 一行一条 JSON-RPC（不是 HTTP/SSE），端口例子 1313 |
| `examples` | `initialize` / `initialized` / `tools/list` / `tools/call` 四段可直接照抄的 JSON |
| `workflow` | 五步推荐流程 |
| `rules` | 工具名下划线与点号等价、id 必须先 list、写工具一次一个撤销、TCP 禁止 `project_load` 等 |
| `tool_groups` | **动态**从注册表按前缀生成的工具分组清单（含每个工具的描述与读/写属性） |
| `current_project` | 当前工程路径、BPM、轨道数、是否允许换工程 |

所以别的 Agent **不需要先读这份文档**也能用起来；新增工具会自动出现在 `tool_groups` 里，
不会出现"文档说 49 个、实际 64 个"的分叉。

## 3. 49 个工具

### 只读（9 个，安全）
```
project_get_summary        工程概览（轨道数/BPM/拍号/长度）
project_list_tracks        轨道列表（id/名称/类型/音量/静音/独奏/armed）
project_list_clips         片段列表（可按 track_id / kind 过滤）
project_list_notes         某个 MIDI 片段的音符
project_list_automation    自动化曲线与控制点
mix_get_graph              某条轨的节点图（节点 + 连线）
mix_get_param              节点参数的当前值与量程
transport_get_state        走带状态（播放中/播放头/BPM）
meter_get_levels           主输出 + **每轨**峰值电平
```

### 插件（4 个）
```
plugin_list_installed   这台电脑上**已安装的 VST3**（读插件库缓存；query / instrument_only 过滤）
plugin_add_to_track     加载插件到轨道：乐器替换该轨乐器；效果器新建 FX 节点并自动串到推子/输出前
plugin_get_params       列出插件真实参数（index / name / value01 / text / 量程）
plugin_set_param        写插件参数（value01 0..1，setValueNotifyingHost）
```

> 插件列表来自 **插件库缓存**（文件管理器 → 插件库 → 重新扫描）。
> 没扫过会返回 `no_plugin_cache`、缓存过期会返回 `plugin_cache_stale` —— AI 会如实告诉用户去重扫，
> 不会瞎编一个装不了的插件。**加载插件需要界面运行中的会话**（headless `--mcp` 没有音频引擎）。

### 写入（21 个，每次调用 = 一条 undo）
```
project_set_bpm / project_set_time_signature
project_add_track / project_rename_track / project_remove_track（需 confirm）
project_set_track_volume（dB） / project_set_track_pan / project_set_track_flag
clip_add_midi / clip_move / clip_resize / clip_delete（需 confirm）
note_add / note_update / note_delete / notes_add_many（≤4096）
mix_set_param                节点参数（用**物理值**，量程见 mix_get_param）
automation_add_track / automation_create / automation_add_point
automation_write_point / automation_set_curve
transport_play / transport_stop / transport_seek
project_undo / project_redo / project_save
```

### 重动作（4 个）
```
export_audio        导出 .wav / .ogg / .mp3（离线渲染，headless 也能出；.mp3 需本机 LAME）
export_midi         导出标准 MIDI 文件
file_import_audio   导入音频文件到音频轨
project_load        会话内换工程（**TCP 活会话里禁用**）
```

### AI 专属分析（3 个）
```
analysis_get_loudness   响度 LUFS / 峰值 / RMS / 削顶% / 直流偏移 + 建议
analysis_get_spectrum   5 个频段占比 + 谱心 Hz
analysis_detect_key     调性 + 置信度 + 12 维色度
```

### 联网（2 个，第 67 轮）
```
web_search   { query, count?, ori_question? }
             实时网页结果：title / url / snippet / summary / date / site / score
             走 **DeepSeek 官方搜索**（与聊天的 Key 同一个，5 元/千次，5 QPS）
             支持 site: / -site: / "精确短语" / lang:zh / after:2025 / before:2026
             summary 是 600~800 字的"给模型读"的摘要（这里截到 400 字）
web_fetch    { url }  把一页读成 Markdown 正文（截断 8000 字）
             只对最相关的 1~2 条用，别对结果列表每条都抓
```
> 没在设置里填 AI 的 API Key 时，这两个工具**不会出现**（避免模型反复调一个必然失败的工具）。

### 作曲编排（1 个）
```
clip_duplicate   把 MIDI 片段（含音符/力度/声像/表情/expressionCc）复制 N 份，
                 按 spacing_beats 排开 —— 写 4 小节动机 → 复制成主歌/副歌，
                 一次调用整批一个 undo。只支持 MIDI 片段。
```

> **插件参数持久化**：`plugin_set_param` 写完会立刻 `CapturePluginStatesToModel()`，
> 自动保存 / 崩溃恢复 / 重新打开工程都会带上 AI 调过的音色（不用等手动 Ctrl+S）。

---

## 4. 典型流程（照抄即可）

### 4.1 "给我编一段 8 小节旋律并导出"

```
1. project_set_bpm            { bpm: 96 }
2. project_add_track          { type: "instrument", name: "AI 旋律" }   → 记住 track_id
3. clip_add_midi              { track_id, start_beat: 0, length_beats: 32 } → 记住 clip_id
4. notes_add_many             { clip_id, notes: [ {pitch, start_beat, length_beats, velocity}, ... ] }
5. project_set_track_volume   { track_id, db: -3 }
6. analysis_get_loudness      {}          ← 看看够不够响、有没有削顶
7. export_audio               { path: "D:\\work\\out.wav" }
8. project_save               { path: "D:\\work\\song.jhost" }
```

⚠️ **用 `notes_add_many`，别循环调 `note_add`**：一个个写会触发几百次全量重建，
播放会被掐断；`notes_add_many` 只在末尾重建一次，而且**整批只占一步 undo**。

⚠️ `start_beat` / `length_beats` 在音符级是**相对片段起点**的，不是绝对拍位。

### 4.2 "帮我看看混音有什么问题"

```
meter_get_levels            {}      ← 每轨峰值，找出过响/没声的轨
analysis_get_spectrum       {}      ← 低频糊 / 高频刺
analysis_get_loudness       {}      ← 总响度与削顶
project_set_track_volume    { track_id, db: ... }   ← 按建议调
```

### 4.3 "加一个合成器 / 混响，并调一下"

```
1. plugin_list_installed      { query: "Dexed" }            ← 先确认装了没有（也可 instrument_only:true）
2. project_add_track          { type: "instrument", name: "Lead" } → track_id
3. plugin_add_to_track        { track_id, name: "Dexed" }   ← VSTi：替换该轨乐器
4. plugin_get_params          { track_id, node_id, query: "cutoff" } → param_index
5. plugin_set_param           { track_id, node_id, param_index, value01: 0.35 }
6. clip_add_midi + notes_add_many                           ← 写音符，弹这个合成器
7. plugin_add_to_track        { track_id, name: "CylinderReverb" }  ← VSTfx：自动串到推子前
8. mix_get_graph              { track_id }                  ← 核对节点与连线
```

> 效果器默认 `connect=true`，会插到「推子/输出」之前，立刻可听；返回 `connected:false` + `warning`
> 表示图里没有上游连接（要用户手动接线），AI 会把这件事说清楚。
> 插件参数改动**不是 undo 步骤**（和用户在插件界面里拧一样），返回里带 `undoable:false`；
> 但会立刻写回工程模型（见 §3 的"插件参数持久化"）。

### 4.4 "独立编一首 16 小节"（作曲）

```
1. project_set_bpm              { bpm: 100 }
2. project_add_track            { type:"instrument", name:"Drums" }   → 多条轨重复
3. plugin_add_to_track          { track_id, name:"Dexed" }            ← 乐器从插件库挑
4. clip_add_midi                { track_id, start_beat:0, length_beats:4 } → clip_id
5. notes_add_many               { clip_id, notes:[…12~32 个音符…] }    ← 写动机
6. clip_duplicate               { clip_id, count:3, spacing_beats:4 } ← 变成 16 小节
   … 鼓/贝斯/和弦/旋律各来一遍 …
7. project_set_track_volume     / mix_set_param                       ← 粗混
8. export_audio                 { path:"D:\\work\\out.wav" }
9. analysis_get_loudness        {}                                    ← 检查响度/削顶
```

> `clip_duplicate` 只支持 MIDI 片段；音频片段复制请用界面里的 Ctrl+C/V。
> AI 一次对话最多 40 轮工具调用，够写完一首短曲。

### 4.5 想反悔

```
project_undo                {}      ← 一次调用 = 一步，整批音符一步撤回
```

### 4.6 对话历史（应用内 AI 窗口）

- 每个工程一份：`<工程名>.august-chat.json`（与 `.jhost` 同目录）；
- 重新打开工程 → AI 窗口自动载回上一次的对话；
- 未保存工程：`%APPDATA%/August/ai-chats/untitled.json`；
- 窗口里「清空」= 清空并删除该工程的历史文件（不动工程内容）；
- 历史会自动裁剪（保留最近 200 条，超长工具结果截断到 12k 字符），不会让工程文件/上下文爆掉。

---

## 5. 错误处理约定

- 成功：`{ "ok": true, ... }`
- 失败：`{ "ok": false, "error": "<机器可读>", "message": "<给人看，含怎么修>" }`
- 删除类（`project_remove_track` / `clip_delete`）**必须传 `confirm: true`**，
  否则报 `confirm_required`，且**模型一个字节都不动**。
- 工具内部抛异常或自己报失败 → 本次调用**整体回滚**（不会留下改了一半的工程）。

常见错误码：`track_not_found` / `clip_not_found` / `not_midi_clip` /
`graph_not_found` / `node_not_found` / `param_out_of_range` /
`confirm_required` / `file_not_found` / `no_curve_here` / `not_supported_live`。

---

## 6. 已知限制（说在前面）

1. **重开已有工程后，headless（`--mcp`）会话的分析/导出目前可能是静音**。
   模型里音符、轨道、连线都在（界面打开有声），但内置乐器在离线渲染里没出声。
   **同一会话里新建的内容分析/导出正常**。要看已有工程的分析，请用 **TCP 活会话**。
   （已修掉其中一环：`--mcp` 载入后现在会同步节点图 + 重建播放快照；剩余问题待查。）
2. **导出长度下限 16 拍**：4 拍的小品导出是 8 秒 @120BPM，后面 3 小节静音 —— 宿主既有行为。
3. headless 会话**刻意不加载第三方 VST3 插件**（避免崩溃面）；带插件的轨道在
   headless 分析/导出里可能发不出声，界面里正常。
4. 组轨道 / 自动化轨道目前只能由 `automation_add_track` 建，普通组轨还不能新建。
5. 单次 `notes_add_many` 上限 4096 个音符。
6. 音频片段还不能从 MCP 导入后编辑（归一化/淡入淡出等），只能导入。

---

## 7. 自己写脚本调（Python 示例）

```python
import json, subprocess

EXE = r"C:\path\to\August\build\August_artefacts\Debug\August.exe"

class August:
    def __init__(self, project=None):
        args = [EXE, "--mcp"] + ([project] if project else [])
        self.p = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL, text=True, encoding="utf-8", bufsize=1)
        self.id = 0
        self._send("initialize", {"protocolVersion": "2025-06-18"})

    def _send(self, method, params=None, want=True):
        self.id += 1
        msg = {"jsonrpc": "2.0", "id": self.id, "method": method}
        if params is not None: msg["params"] = params
        self.p.stdin.write(json.dumps(msg, ensure_ascii=False) + "\n"); self.p.stdin.flush()
        if not want: return None
        while True:
            d = json.loads(self.p.stdout.readline())
            if d.get("id") == self.id:
                r = d["result"]
                return json.loads(r["content"][0]["text"]) if r.get("content") else r

    def call(self, name, args=None):
        return self._send("tools/call", {"name": name, "arguments": args or {}})

aug = August()                                   # 或 August(r"D:\work\song.jhost")
aug.call("project_set_bpm", {"bpm": 96})
t = aug.call("project_add_track", {"type": "instrument", "name": "AI 旋律"})["track_id"]
c = aug.call("clip_add_midi", {"track_id": t, "start_beat": 0, "length_beats": 32})["clip_id"]
scale = [60, 62, 64, 65, 67, 69, 71, 72]
notes = [{"pitch": scale[i % 8], "start_beat": i * 0.5,
          "length_beats": 0.45, "velocity": 0.8} for i in range(64)]
print("写入", aug.call("notes_add_many", {"clip_id": c, "notes": notes})["added"], "个音符")
print("响度", aug.call("analysis_get_loudness")["peak_db"])
print("导出", aug.call("export_audio", {"path": r"D:\work\out.wav"})["seconds"], "秒")
```

> 注意：工具结果在 `result.content[0].text` 里（里面是一段 JSON 文本），
> 不是直接在 `result` 上 —— 这是标准 MCP 的封装方式。

---

## 8. 相关文档

- 设计规划：`docs/MCP工具制作规划.md`
- 落地记录：第 61 轮（协议骨架）/ 62（写工具）/ 63（重动作）/ 64（分析 · 电平 · TCP）
- 界面用法（非 MCP）：August 里按 **F1**（键盘钢琴开着时按 **Ctrl+H**）看使用说明书
