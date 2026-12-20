"""找出"源文件没变、但它 include 的项目头文件变了"的目标文件（ABI 隐患）。

为什么需要这个（硬约束 3）：
  手工 cl/link 构建没有依赖跟踪。改了某个 .h（比如给类加成员），
  只重编"改过的 .cpp"会留下按**旧类布局**编译的 .obj；
  它们在 new/访问成员时用的是旧偏移 → 堆被写坏 → 崩溃（第 38、76 轮各踩一次）。

用法（在项目根目录）：
  python build/stale.py                 # 只报告
  python build/stale.py --objs <目录>    # 指定 obj 目录（默认 build/August.dir/Debug）
退出码 1 = 有过期目标文件（需要重编）。
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "Source")

INCLUDE_RE = re.compile(r'^\s*#\s*include\s+"([^"]+)"')


def ProjectHeaders(index):
    """把"文件名 -> 绝对路径"建成索引（项目里的 #include 基本都写子目录相对名）。"""
    for base, _dirs, files in os.walk(SRC):
        for name in files:
            if name.endswith((".h", ".hpp")):
                index.setdefault(name, []).append(os.path.join(base, name))


def Resolve(include, current_dir, index):
    candidate = os.path.normpath(os.path.join(current_dir, include))
    if os.path.isfile(candidate):
        return candidate
    # 退化成"按文件名找"（Source/UI/xxx.h 从别处 include 时常见）
    name = os.path.basename(include)
    hits = index.get(name)
    if hits and len(hits) == 1:
        return hits[0]
    if hits:
        # 多个同名：优先路径后缀匹配最长的
        best = None
        for hit in hits:
            if hit.replace("\\", "/").endswith(include.replace("\\", "/")):
                best = hit
        return best or hits[0]
    return None


def NewestHeaderTime(cpp_path, index, cache, stack=None):
    """递归算这个 .cpp 依赖的项目头文件里最新的 mtime。"""
    cpp_path = os.path.normpath(cpp_path)
    if cpp_path in cache:
        return cache[cpp_path]
    stack = stack or set()
    if cpp_path in stack:
        return 0.0
    stack.add(cpp_path)

    newest = 0.0
    try:
        with open(cpp_path, encoding="utf-8", errors="ignore") as handle:
            for line in handle:
                match = INCLUDE_RE.match(line)
                if not match:
                    continue
                header = Resolve(match.group(1), os.path.dirname(cpp_path), index)
                if header is None or header == cpp_path:
                    continue
                newest = max(newest, os.path.getmtime(header),
                             NewestHeaderTime(header, index, cache, stack))
    except OSError:
        pass

    stack.discard(cpp_path)
    cache[cpp_path] = newest
    return newest


def main():
    obj_dir = os.path.join(ROOT, "build", "August.dir", "Debug")
    if "--objs" in sys.argv:
        obj_dir = sys.argv[sys.argv.index("--objs") + 1]
    if not os.path.isdir(obj_dir):
        print("找不到 obj 目录:", obj_dir)
        return 2

    index = {}
    ProjectHeaders(index)
    cache = {}

    stale = []
    missing = []
    for base, _dirs, files in os.walk(SRC):
        for name in files:
            if not name.endswith(".cpp"):
                continue
            cpp = os.path.join(base, name)
            rel = os.path.relpath(cpp, SRC).replace("\\", "/")
            # cc.sh 把所有 obj **拍平**放在同一个目录（Source/UI/X.cpp -> Debug/X.obj）
            obj = os.path.join(obj_dir, os.path.splitext(name)[0] + ".obj")
            if not os.path.isfile(obj):
                missing.append(rel)
                continue
            newest = NewestHeaderTime(cpp, index, cache)
            if newest > os.path.getmtime(obj):
                stale.append(rel)

    if missing:
        print("从未编译过的源文件（%d）：" % len(missing))
        for item in missing:
            print("   ", item)
    if stale:
        print("★ 头文件比 obj 新，必须重编（%d 个）：" % len(stale))
        for item in stale:
            print("   Source/" + item)
        return 1

    print("没有过期目标文件（%d 个 .cpp 都已是最新）" % sum(
        1 for b, _d, fs in os.walk(SRC) for f in fs if f.endswith(".cpp")))
    return 0


if __name__ == "__main__":
    sys.exit(main())
