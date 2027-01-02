#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <cstdint>
#include <cstring>

#include "Backend.h"
#include "Process.h"

namespace rp::backend {

    namespace {

        namespace fs = std::filesystem;

        // 离开时删除，用于存放日志与 __dso_handle 的弱定义目标
        class TemporaryDirectory {
          public:
            TemporaryDirectory() {
                std::error_code error;
                std::string name = (fs::temp_directory_path(error) / "rp-link-XXXXXX").string();
                if (error || !::mkdtemp(name.data())) throw Failure("不能建立临时目录");
                path = name;
            }
            ~TemporaryDirectory() {
                std::error_code ignored;
                if (!path.empty()) fs::remove_all(path, ignored);
            }
            TemporaryDirectory(const TemporaryDirectory&) = delete;

            fs::path path;
        };

        // 依次尝试各个命令，直到找到存在的并成功；都不存在时报 missing
        void runCommands(const std::vector<std::vector<std::string>>& commands, const char* missing, const fs::path& log) {
            for (const std::vector<std::string>& command : commands) {
                const int status = runProgram(command, log.string());
                if (status == 127) continue;
                if (status == 0) return;
                std::string output = readFile(log);
                while (!output.empty() && output.back() == '\n') output.pop_back();
                throw Failure("链接失败（" + command[0] + "）：" + output);
            }
            throw Failure(missing);
        }

        std::string chosen(const char* variable) {
            const char* value = std::getenv(variable);
            return value ? value : "";
        }

        // RP_LD_WAIT 时等它出现：安卓版第一次打开时在后台解压链接器，完成后才有这个文件
        void waitExecutable(const std::string& path) {
            for (int i = 0; i < 1200 && ::access(path.c_str(), X_OK) != 0; ++i) ::usleep(100000);
        }

        // 后端只执行链接器 ld，绝不执行任何编译器。RP_LD 指定时只用它（RP_LD_WAIT 时等它解压出来），
        // 否则依次试本程序旁边的 ld、ld、ld.lld、gld
        std::vector<std::vector<std::string>> linkerCommands(const std::vector<std::string>& options) {
            std::vector<std::string> linkers;
            if (const std::string linker = chosen("RP_LD"); !linker.empty()) {
                if (std::getenv("RP_LD_WAIT")) waitExecutable(linker);
                linkers = {linker};
            } else {
                // 本程序旁边的 ld：安卓版把 ld 放在同一个 lib 目录里，改名为 libgld.so
                std::error_code error;
                const fs::path exeDirectory = fs::read_symlink("/proc/self/exe", error).parent_path();
                if (!error) {
                    for (const char* name : {"libgld.so", "libld.so", "ld"}) {
                        const fs::path candidate = exeDirectory / name;
                        if (fs::exists(candidate, error)) linkers.push_back(candidate.string());
                    }
                }
                linkers.insert(linkers.end(), {"ld", "ld.lld", "gld"});
            }
            std::vector<std::vector<std::string>> commands;
            for (const std::string& linker : linkers) {
                commands.push_back({linker});
                commands.back().insert(commands.back().end(), options.begin(), options.end());
            }
            return commands;
        }

        // 链接 .so：ld -shared 目标文件与 libraries 指定的系统库（每个库名加 -l，默认 stdc++）。
        // 直接用 ld 时没有启动文件提供 __dso_handle，补一个弱定义的目标（内部用 compile 编一小段 IR）。
        void linkShared(const std::vector<fs::path>& objects, const fs::path& output, const std::vector<std::string>& libraries) {
            TemporaryDirectory directory;
            fs::path stubObject = directory.path / "handle.o";
            {
                try {
                    compile("@__dso_handle = weak hidden global ptr null, align 8\n", stubObject, 0);
                } catch (...) {
                    stubObject.clear();
                }
            }
            std::vector<std::string> options = {"-shared", "--eh-frame-hdr", "-z", "noexecstack", "-z", "max-page-size=16384", "-s"};
            for (const fs::path& object : objects) options.push_back(object.string());
            // 链接标准：除恒需的 -lc 外一律 --as-needed——无未定义符号引用的库不产生 DT_NEEDED（此前 -lm 无条件链入，致所有产物白链 libm）
            options.push_back("--as-needed");
            for (const std::string& library : libraries) options.push_back("-l" + library);
            options.push_back("-lm");
            options.insert(options.end(), {"--no-as-needed", "-lc"});
            if (!stubObject.empty()) options.push_back(stubObject.string());
            options.insert(options.end(), {"-o", output.string()});
            runCommands(linkerCommands(options), "没有找到链接器 ld，可以用环境变量 RP_LD 指定", directory.path / "log");
        }

        // nostdlib 准入：后端三元组 x86_64-linux + 全部目标文件零未定义符号 + 无
        // @llvm.global_ctors 定义（构造器表在无 crt 世界里无人执行，必须排除）。
        // 只认 ELF64 小端（后端自产目标即此形态）；任何解析异常一律不准入、回退常规链接。
        bool nostdlibEligible(const std::vector<fs::path>& objects, bool& hasStart) {
            hasStart = false;  // 前端已发裸 @_start 时为真（直连不叠 stub，见 linkExecutable）
            const std::string triple = defaultTargetTriple();
            if (triple.rfind("x86_64-", 0) != 0 || triple.find("-linux") == std::string::npos) return false;
            for (const fs::path& object : objects) {
                std::string bytes;
                try { bytes = readFile(object); } catch (...) { return false; }
                const auto* b = reinterpret_cast<const unsigned char*>(bytes.data());
                const size_t n = bytes.size();
                auto rd16 = [&](size_t off) -> uint32_t { return off + 1 < n ? (uint32_t)b[off] | ((uint32_t)b[off + 1] << 8) : 0xFFFFFFFFu; };
                auto rd32 = [&](size_t off) -> uint32_t {
                    return off + 3 < n ? (uint32_t)b[off] | ((uint32_t)b[off + 1] << 8) | ((uint32_t)b[off + 2] << 16) | ((uint32_t)b[off + 3] << 24) : 0xFFFFFFFFu;
                };
                auto rd64 = [&](size_t off) -> uint64_t {
                    return off + 7 < n ? (uint64_t)rd32(off) | ((uint64_t)rd32(off + 4) << 32) : 0xFFFFFFFFFFFFFFFFull;
                };
                if (n < 64 || b[0] != 0x7f || b[1] != 'E' || b[2] != 'L' || b[3] != 'F' || b[4] != 2 || b[5] != 1) return false;
                const uint64_t shoff = rd64(0x28);
                const uint32_t shentsize = rd16(0x3a);
                const uint32_t shnum = rd16(0x3c);
                if (shoff == 0 || shentsize < 64 || shnum == 0 || shnum == 0xFFFF) return false;
                struct Sec { uint32_t type; uint64_t off; uint64_t size; uint32_t link; uint64_t entsize; };
                std::vector<Sec> secs;
                for (uint32_t i = 0; i < shnum; ++i) {
                    const size_t o = (size_t)shoff + (size_t)i * shentsize;
                    if (o + 64 > n) return false;
                    secs.push_back({rd32(o + 4), rd64(o + 24), rd64(o + 32), rd32(o + 40), rd64(o + 56)});
                }
                for (const Sec& s : secs) {
                    if (s.type != 2) continue;  // SHT_SYMTAB
                    if (s.link >= secs.size() || s.entsize < 24 || (s.size % s.entsize) != 0) return false;
                    const Sec& str = secs[s.link];
                    if (str.off > n || str.size > n - str.off) return false;
                    const uint64_t count = s.size / s.entsize;
                    for (uint64_t i = 0; i < count; ++i) {
                        const size_t o = (size_t)s.off + (size_t)i * (size_t)s.entsize;
                        if (o + 24 > n) return false;
                        const uint32_t nameOff = rd32(o);
                        const uint32_t shndx = rd16(o + 6);
                        if (nameOff >= str.size) return false;
                        const char* base = reinterpret_cast<const char*>(b + str.off);
                        const size_t room = (size_t)(str.size - nameOff);
                        const void* nul = std::memchr(base + nameOff, '\0', room);
                        if (!nul) return false;
                        const std::string name(base + nameOff, (size_t)((const char*)nul - (base + nameOff)));
                        if (shndx == 0 && !name.empty()) return false;              // 未定义符号：须 libc 世界
                        if (shndx != 0 && name == "llvm.global_ctors") return false;  // 构造器无人执行：排除
                        if (shndx != 0 && name == "_start") hasStart = true;             // 前端裸入口已在对象内
                    }
                }
            }
            return true;
        }

        // nostdlib 入口 stub：call @main 后以其返回值走 sys_exit(60)；只在准入时编入（同 __dso_handle 先例）
        const char* kNostdlibStartIR = R"RPIR(
declare i32 @main()
define void @_start() {
entry:
  %r = call i32 @main()
  %v = zext i32 %r to i64
  %x = call i64 asm sideeffect "syscall", "={rax},0,{rdi},~{rcx},~{r11}"(i64 60, i64 %v)
  unreachable
}
)RPIR";

        // 链接可执行程序：ld -pie，启动文件 Scrt1.o/crti.o/crtn.o 按精确文件名在 ld 的搜索目录里找（-l:），
        // 动态加载器按本机架构。后端不认识 gcc/clang，不找任何目录，只拼这几个参数。
        void linkExecutable(const std::vector<fs::path>& objects, const fs::path& output, const std::vector<std::string>& libraries) {
            TemporaryDirectory directory;
            // 极简 nostdlib 形态（机会性）：准入时走 _start+sys_exit 直连静态可执行（无 INTERP、
            // 无 libc 启动）；stub 编译或链接任何失败都回退下方常规动态链接，行为不变。
            bool hasStart = false;
            if (nostdlibEligible(objects, hasStart)) {
                try {
                    std::vector<std::string> nostdlibOptions = {"-nostdlib", "-no-pie", "-z", "noexecstack"};
                    if (!hasStart) {  // 前端未发裸 _start 才编 stub；已发则直连不叠加
                        const fs::path startObject = directory.path / "start.o";
                        compile(kNostdlibStartIR, startObject, 0);
                        nostdlibOptions.push_back(startObject.string());
                    }
                    for (const fs::path& object : objects) nostdlibOptions.push_back(object.string());
                    nostdlibOptions.insert(nostdlibOptions.end(), {"-o", output.string()});
                    runCommands(linkerCommands(nostdlibOptions), "没有找到链接器 ld，可以用环境变量 RP_LD 指定", directory.path / "log");
                    return;
                } catch (...) {
                    // 回退常规链接
                }
            }
            std::vector<std::string> options = {"-pie", "--eh-frame-hdr", "-z", "noexecstack", "-z", "relro"};
#if defined(__x86_64__)
            options.insert(options.end(), {"--dynamic-linker", "/lib64/ld-linux-x86-64.so.2"});
#elif defined(__aarch64__)
            options.insert(options.end(), {"--dynamic-linker", "/lib/ld-linux-aarch64.so.1"});
#elif defined(__arm__)
            options.insert(options.end(), {"--dynamic-linker", "/lib/ld-linux-armhf.so.3"});
#elif defined(__i386__)
            options.insert(options.end(), {"--dynamic-linker", "/lib/ld-linux.so.2"});
#endif
            options.insert(options.end(), {"-l:Scrt1.o", "-l:crti.o"});
            for (const fs::path& object : objects) options.push_back(object.string());
            // 链接标准同上：-ldl 与 libraries（默认 stdc++ 等）及 -lm 全部 --as-needed，无引用不链；仅 -lc 为启动/运行界面恒需
            options.push_back("--as-needed");
            options.push_back("-ldl");
            for (const std::string& library : libraries) options.push_back("-l" + library);
            options.insert(options.end(), {"-lm", "--no-as-needed", "-lc", "-l:crtn.o", "-o", output.string()});
            runCommands(linkerCommands(options), "没有找到链接器 ld，可以用环境变量 RP_LD 指定", directory.path / "log");
        }

    }  // namespace

    void link(const std::vector<fs::path>& objects, const std::filesystem::path& output, const std::vector<std::string>& libraries, bool shared) {
        if (objects.empty()) throw Failure("没有要链接的目标文件");
        if (shared) {
            linkShared(objects, output, libraries);
        } else {
            linkExecutable(objects, output, libraries);
        }
    }

}  // namespace rp::backend
