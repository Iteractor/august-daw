#include "PluginLibrary.h"

#include "AppLog.h"
#include "ClapPluginFormat.h"
#include "AppSettings.h"

#include <set>

namespace august {

namespace {

const juce::Identifier kNodePluginCacheRoot { "AugustPluginCache" };

bool ContainsPath (const std::vector<juce::File>& dirs, const juce::File& f)
{
    const auto target = f.getFullPathName();
    for (const auto& d : dirs)
        if (d.getFullPathName().equalsIgnoreCase (target))
            return true;
    return false;
}

void AddIfDirectory (std::vector<juce::File>& dirs, const juce::File& f)
{
    if (f.isDirectory() && ! ContainsPath (dirs, f))
        dirs.push_back (f);
}

// VST3 的类别串（"Fx|Reverb" / "Instrument|Synth"）拆成一级/二级。
// 注意：不同插件商写法不统一（有的只给 "Fx"、有的给 "Fx|Reverb|Plate"），
// 所以这里只取**第一段**做二级，剩下的丢掉（界面上不展开三级，避免噪音）。
void SplitCategory (const juce::String& raw, bool is_instrument,
                    juce::String& group_out, juce::String& subgroup_out)
{
    group_out = is_instrument ? juce::String (u8"乐器") : juce::String (u8"效果");

    juce::String s = raw.trim();
    if (s.isEmpty())
    {
        subgroup_out.clear();
        return;
    }

    auto parts = juce::StringArray::fromTokens (s, "|", "");
    parts.trim();
    parts.removeEmptyStrings();

    // 各家用得极不统一（实测样本）：
    // "Fx|Modulation"                              -> 想要 Modulation
    // "Instrument|Synth"                           -> 想要 Synth
    // "Fx|Fx|Dynamics"                             -> 想要 Dynamics（重复了 Fx）
    // "Instrument|Instrument|Sampler|Instrument|Drum|Stereo" -> 想要 Sampler
    // 规则：**取第一个与第一段不同的段**（跳过重复的前缀）；若全相同/只有一段则留空
    //（界面归到"其它"）。这比"取第 2 段"更贴合上面四种写法。
    subgroup_out.clear();
    for (int i = 1; i < parts.size(); ++i)
    {
        if (! parts[i].equalsIgnoreCase (parts[0]))
        {
            subgroup_out = parts[i].trim();
            break;
        }
    }
}

} // namespace

//==============================================================================
std::vector<juce::File> GetPluginSearchDirectories()
{
    std::vector<juce::File> dirs;

    // ---- ① 标准 VST3 位置（Windows）----
    // 64 位宿主看的是 Common Files\VST3；32 位那个也列出来（不隐藏用户的东西，
    // 界面上会标出来 —— 能不能加载由格式层判断）。
    AddIfDirectory (dirs, juce::File ("C:/Program Files/Common Files/VST3"));
    AddIfDirectory (dirs, juce::File ("C:/Program Files (x86)/Common Files/VST3"));
    AddIfDirectory (dirs, juce::File ("C:/Program Files/VST3"));

    // ---- ② JUCE 提供的"标准位置"（跨机器更稳）----
    // JUCE 没有 "Common Files" 专用枚举，用 Program Files + "Common Files" 拼
    // （x86 那个也试一下：32 位插件放进去了也应能被列出来）。
    AddIfDirectory (dirs, juce::File::getSpecialLocation (juce::File::globalApplicationsDirectory)
                              .getChildFile ("Common Files").getChildFile ("VST3"));
    AddIfDirectory (dirs, juce::File::getSpecialLocation (juce::File::globalApplicationsDirectoryX86)
                              .getChildFile ("Common Files").getChildFile ("VST3"));

    // ---- ③ 用户级位置（不需要管理员权限的安装器常放这）----
    const auto app_data = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
    AddIfDirectory (dirs, app_data.getChildFile ("VST3"));
    AddIfDirectory (dirs, app_data.getChildFile ("August").getChildFile ("VST3"));
    AddIfDirectory (dirs, app_data.getChildFile ("VST3").getChildFile ("Plugins"));
    AddIfDirectory (dirs, juce::File::getSpecialLocation (juce::File::userHomeDirectory)
                              .getChildFile ("VST3"));
    AddIfDirectory (dirs, juce::File::getSpecialLocation (juce::File::userDocumentsDirectory)
                              .getChildFile ("VST3"));

    // （用户："让插件库可以扫描的更全面"）：
    // 常见第三方/旧版安装器位置：Steinberg 目录、ProgramData、LocalAppData 下的
    // Common\VST3（很多新安装器放这里，不需要管理员权限，以前完全扫不到）。
    AddIfDirectory (dirs, juce::File ("C:/Program Files/Common Files/Steinberg/VST3"));
    AddIfDirectory (dirs, juce::File ("C:/Program Files (x86)/Common Files/Steinberg/VST3"));
    AddIfDirectory (dirs, juce::File ("C:/Program Files/Steinberg/VST3"));
    AddIfDirectory (dirs, juce::File ("C:/Program Files (x86)/Steinberg/VST3"));
    const auto local_app = app_data.getChildFile ("..").getChildFile ("Local");
    AddIfDirectory (dirs, local_app.getChildFile ("VST3"));
    AddIfDirectory (dirs, local_app.getChildFile ("Programs").getChildFile ("Common").getChildFile ("VST3"));
    AddIfDirectory (dirs, local_app.getChildFile ("Programs").getChildFile ("Common")
                              .getChildFile ("Steinberg").getChildFile ("VST3"));
    AddIfDirectory (dirs, juce::File::getSpecialLocation (juce::File::commonApplicationDataDirectory)
                              .getChildFile ("VST3"));
    AddIfDirectory (dirs, juce::File::getSpecialLocation (juce::File::commonApplicationDataDirectory)
                              .getChildFile ("Steinberg").getChildFile ("VST3"));

    // 其它盘符上的常见位置：不少用户把插件 / 音色装在 D: / E: 的 VST3 目录，
    // 但从来没在"用户目录"里；逐个盘符检查几个标准相对路径（只判断目录是否存在，很快）。
    juce::Array<juce::File> roots;
    juce::File::findFileSystemRoots (roots);
    for (const auto& root : roots)
    {
        AddIfDirectory (dirs, root.getChildFile ("VST3"));
        AddIfDirectory (dirs, root.getChildFile ("VST"));
        AddIfDirectory (dirs, root.getChildFile ("Plugins").getChildFile ("VST3"));
        AddIfDirectory (dirs, root.getChildFile ("Program Files").getChildFile ("Common Files")
                                  .getChildFile ("VST3"));
        AddIfDirectory (dirs, root.getChildFile ("Program Files").getChildFile ("VST3"));
        AddIfDirectory (dirs, root.getChildFile ("Program Files (x86)").getChildFile ("Common Files")
                                  .getChildFile ("VST3"));
        AddIfDirectory (dirs, root.getChildFile ("Program Files").getChildFile ("Common Files")
                                  .getChildFile ("Steinberg").getChildFile ("VST3"));
    }

    // 用户自定义（插件库「添加目录…」或设置里加的）
    for (const auto& d : GetUserPluginDirectories())
        AddIfDirectory (dirs, d);

    // CLAP 标准目录（%COMMONPROGRAMFILES%\CLAP 等）。用户自定义目录
    // 同样会被 ScanAllPlugins 递归查找 .clap 文件。
    AddIfDirectory (dirs, juce::File ("C:/Program Files/Common Files/CLAP"));
    AddIfDirectory (dirs, juce::File ("C:/Program Files/CLAP"));
    AddIfDirectory (dirs, app_data.getChildFile ("August").getChildFile ("CLAP"));
    AddIfDirectory (dirs, app_data.getChildFile ("CLAP"));
    AddIfDirectory (dirs, juce::File::getSpecialLocation (juce::File::userHomeDirectory)
                              .getChildFile (".clap"));

    return dirs;
}

//==============================================================================
// 用户自定义插件目录：存在 AppSettings 里（换行分隔的绝对路径）。
std::vector<juce::File> GetUserPluginDirectories()
{
    std::vector<juce::File> out;
    const auto raw = GetPluginSearchPathsSetting();
    for (const auto& line : juce::StringArray::fromLines (raw))
    {
        const auto t = line.trim();
        if (t.isEmpty())
            continue;
        juce::File f (t);
        if (f.isDirectory())
            out.push_back (f);
    }
    return out;
}

void SetUserPluginDirectories (const std::vector<juce::File>& dirs)
{
    juce::StringArray lines;
    for (const auto& d : dirs)
        lines.add (d.getFullPathName());
    SetPluginSearchPathsSetting (lines.joinIntoString ("\n"));
}

//==============================================================================
// `.vst3` 包的真实大小。
// Windows 上包是**目录**（Contents\x86_64-win\xxx.vst3），
// `File::getSize()` 对目录一律返回 0 —— 这就是"插件大小全是 0 bytes"的原因。
juce::int64 GetPluginBundleSizeBytes (const juce::File& bundle)
{
    if (! bundle.exists())
        return 0;
    if (! bundle.isDirectory())
        return bundle.getSize();

    juce::int64 total = 0;
    for (const auto& entry : juce::RangedDirectoryIterator (bundle, true, "*",
                                                            juce::File::findFiles))
        total += entry.getFile().getSize();
    return total;
}

//==============================================================================
std::vector<juce::File> FindVst3Bundles (const juce::File& dir)
{
    std::vector<juce::File> out;
    if (! dir.isDirectory())
        return out;

    // Windows 上 `.vst3` 是**目录**（里面 Contents\x86_64-win\*.vst3 才是二进制），
    // 所以 findFilesAndDirectories + 看名字后缀，比"只找文件"更可靠。
    juce::Array<juce::File> children;
    // 不再跳过隐藏目录（部分安装器把 .vst3 放在隐藏的 AppData 目录里）。
    dir.findChildFiles (children,
                        juce::File::findFilesAndDirectories,
                        true, "*.vst3");
    // 判断"是不是包里内部的二进制"：沿父目录向上找，只要 4 层内有个 .vst3 目录祖先、
    // 或 Contents / x86_64-win 这类包内部目录名，就说明当前是内部文件（旧实现用
    // "父目录名包含 win" 会把正常名字里带 win 的目录误杀）。
    auto is_inside_bundle = [] (const juce::File& f)
    {
        auto parent = f.getParentDirectory();
        for (int depth = 0; depth < 4; ++depth)
        {
            if (parent.getFileExtension().equalsIgnoreCase (".vst3"))
                return true;
            const auto name = parent.getFileName();
            if (name.equalsIgnoreCase ("Contents"))
                return true;
            if (name.containsIgnoreCase ("x86_64-win") || name.containsIgnoreCase ("i386-win")
                || name.containsIgnoreCase ("arm64-win"))
                return true;
            parent = parent.getParentDirectory();
        }
        return false;
    };
    for (const auto& f : children)
    {
        if (is_inside_bundle (f))
            continue;
        out.push_back (f);
    }
    return out;
}

std::vector<juce::File> FindClapFiles (const juce::File& dir)
{
    std::vector<juce::File> out;
    if (! dir.isDirectory())
        return out;
    juce::Array<juce::File> children;
    dir.findChildFiles (children, juce::File::findFiles, true, "*.clap");
    for (const auto& f : children)
        out.push_back (f);
    return out;
}

//==============================================================================
PluginScanResult ScanAllPlugins (const std::vector<juce::File>& dirs,
                                 const PluginScanProgress& progress)
{
    PluginScanResult result;
    result.scanned_at = juce::Time::getCurrentTime();

    // 先把所有包找出来（才能给出 "N/M" 的进度）。
    // 多个扫描目录可能互相包含（如 D:\VST3 与 D:\VST3\Sub），
    // 同一个包只保留一次（否则插件库里出现重复条目、还要读两遍元数据）。
    std::vector<juce::File> bundles;
    std::set<juce::String> seen_paths;
    for (const auto& dir : dirs)
    {
        result.scanned_dirs.add (dir.getFullPathName());
        for (const auto& b : FindVst3Bundles (dir))
        {
            const auto key = b.getFullPathName().toLowerCase();
            if (seen_paths.insert (key).second)
                bundles.push_back (b);
        }
        for (const auto& b : FindClapFiles (dir))
        {
            const auto key = b.getFullPathName().toLowerCase();
            if (seen_paths.insert (key).second)
                bundles.push_back (b);
        }
    }
    result.bundle_count = (int) bundles.size();

    if (bundles.empty())
        return result;

    // VST3 元数据读取（会把插件加载起来问它的描述）。
    juce::VST3PluginFormat format;
    august::ClapPluginFormat clap_format;
    juce::OwnedArray<juce::PluginDescription> found;

    int index = 0;
    for (const auto& bundle : bundles)
    {
        if (progress && ! progress (index, (int) bundles.size(), bundle.getFileName()))
            break;   // 用户取消：保留已扫到的部分

        found.clear();
        try
        {
            // findAllTypesForFile 返回 void（把结果填进 found）。
            if (bundle.hasFileExtension ("clap"))
                clap_format.findAllTypesForFile (found, bundle.getFullPathName());
            else
                format.findAllTypesForFile (found, bundle.getFullPathName());
        }
        catch (...)
        {
            // 第三方插件读元数据时崩过（插件自己的 bug）：记为失败，继续扫下一个。
            found.clear();
        }

        if (found.isEmpty())
        {
            ++result.failed_count;
            AppLog::Log ("plugin scan: FAILED " + bundle.getFullPathName());
        }
        else
        {
            // 同一个包里的多个类型共用一份大小：只算一次。
            const juce::int64 bundle_bytes = GetPluginBundleSizeBytes (bundle);
            for (const auto* desc : found)
            {
                if (desc == nullptr)
                    continue;
                PluginEntry e;
                e.name = desc->name;
                e.manufacturer = desc->manufacturerName;
                e.category = desc->category;
                e.path = bundle.getFullPathName();
                e.is_instrument = desc->isInstrument;
                e.is_vst3 = ! bundle.hasFileExtension ("clap");
                e.bundle_bytes = bundle_bytes;
                SplitCategory (desc->category, desc->isInstrument, e.group, e.subgroup);
                result.entries.push_back (std::move (e));
            }
        }
        ++index;
    }

    if (progress)
        progress (index, (int) bundles.size(), {});

    AppLog::Log ("plugin scan: " + juce::String ((int) result.entries.size()) + " plugin(s) from "
                 + juce::String ((int) bundles.size()) + " bundle(s), "
                 + juce::String (result.failed_count) + " failed, dirs="
                 + juce::String (result.scanned_dirs.size()));
    return result;
}

//==============================================================================
namespace
{
juce::File& TestPluginCacheFile()
{
    static juce::File file;
    return file;
}
} // namespace

void SetPluginCacheFileForTest (const juce::File& file)
{
    TestPluginCacheFile() = file;
}

juce::File GetPluginCacheFile()
{
    if (TestPluginCacheFile() != juce::File())
        return TestPluginCacheFile();

    const auto dir = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                         .getChildFile ("August");
    dir.createDirectory();
    return dir.getChildFile ("plugin-cache.json");
}

bool SavePluginCache (const PluginScanResult& result)
{
    auto* root = new juce::DynamicObject();
    root->setProperty ("version", 1);
    root->setProperty ("scannedAt", result.scanned_at.toISO8601 (true));
    root->setProperty ("bundleCount", result.bundle_count);
    root->setProperty ("failedCount", result.failed_count);

    juce::Array<juce::var> dirs;
    for (const auto& d : result.scanned_dirs)
        dirs.add (d);
    root->setProperty ("dirs", dirs);

    juce::Array<juce::var> plugins;
    for (const auto& e : result.entries)
    {
        auto* o = new juce::DynamicObject();
        o->setProperty ("name", e.name);
        o->setProperty ("vendor", e.manufacturer);
        o->setProperty ("category", e.category);
        o->setProperty ("group", e.group);
        o->setProperty ("subgroup", e.subgroup);
        o->setProperty ("path", e.path);
        o->setProperty ("instrument", e.is_instrument);
        o->setProperty ("bytes", (juce::int64) e.bundle_bytes);
        plugins.add (juce::var (o));
    }
    root->setProperty ("plugins", plugins);

    const auto file = GetPluginCacheFile();
    const auto json = juce::JSON::toString (juce::var (root), true);
    if (! file.replaceWithText (json))
        return false;
    return true;
}

PluginScanResult LoadPluginCache()
{
    PluginScanResult result;
    const auto file = GetPluginCacheFile();
    if (! file.existsAsFile())
        return result;

    const auto parsed = juce::JSON::parse (file.loadFileAsString());
    auto* root = parsed.getDynamicObject();
    if (root == nullptr)
        return result;

    result.bundle_count = (int) root->getProperty ("bundleCount");
    result.failed_count = (int) root->getProperty ("failedCount");
    if (const auto t = root->getProperty ("scannedAt").toString(); t.isNotEmpty())
        result.scanned_at = juce::Time::fromISO8601 (t);

    if (auto* dirs = root->getProperty ("dirs").getArray())
        for (const auto& d : *dirs)
            result.scanned_dirs.add (d.toString());

    if (auto* plugins = root->getProperty ("plugins").getArray())
    {
        for (const auto& p : *plugins)
        {
            auto* o = p.getDynamicObject();
            if (o == nullptr)
                continue;
            PluginEntry e;
            e.name = o->getProperty ("name").toString();
            e.manufacturer = o->getProperty ("vendor").toString();
            e.category = o->getProperty ("category").toString();
            e.group = o->getProperty ("group").toString();
            e.subgroup = o->getProperty ("subgroup").toString();
            e.path = o->getProperty ("path").toString();
            e.is_instrument = (bool) o->getProperty ("instrument");
            // 老缓存没有 "bytes" 字段（值 0）—— 补算一次，
            // 这样用户**不需要重扫全部插件**就能看到正确的大小。
            e.bundle_bytes = (juce::int64) o->getProperty ("bytes");
            if (e.bundle_bytes <= 0 && e.path.isNotEmpty())
                e.bundle_bytes = GetPluginBundleSizeBytes (juce::File (e.path));
            if (e.group.isEmpty())
                SplitCategory (e.category, e.is_instrument, e.group, e.subgroup);
            result.entries.push_back (std::move (e));
        }
    }
    juce::ignoreUnused (kNodePluginCacheRoot);
    return result;
}

//==============================================================================
std::vector<PluginCategory> GroupPluginsByCategory (const PluginScanResult& result)
{
    std::vector<PluginCategory> groups;

    PluginCategory all;
    all.name = u8"全部插件";
    for (const auto& e : result.entries)
        all.items.push_back (&e);
    groups.push_back (std::move (all));

    for (const auto want : { juce::String (u8"乐器"), juce::String (u8"效果") })
    {
        PluginCategory c;
        c.name = want;
        for (const auto& e : result.entries)
            if (e.group == want)
                c.items.push_back (&e);
        groups.push_back (std::move (c));
    }
    return groups;
}

juce::StringArray GetSubgroups (const PluginScanResult& result, const juce::String& group)
{
    juce::StringArray out;
    for (const auto& e : result.entries)
    {
        if (group.isNotEmpty() && group != juce::String (u8"全部插件") && e.group != group)
            continue;
        if (e.subgroup.isNotEmpty())
            out.addIfNotAlreadyThere (e.subgroup);
    }
    out.sort (true);
    return out;
}

} // namespace august
