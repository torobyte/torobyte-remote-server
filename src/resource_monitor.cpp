#include "resource_monitor.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <sstream>
#include <utility>
#ifndef _WIN32
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#endif
#ifdef __linux__
#include <cerrno>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <libproc.h>
#include <mach/mach.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include <vector>
#endif

FileDescriptorUsage ReadFileDescriptorUsage() {
  FileDescriptorUsage usage;
#ifndef _WIN32
  rlimit limit{};
  if (getrlimit(RLIMIT_NOFILE, &limit) != 0) {
    usage.limit_query_failed = true;
    return usage;
  }
  usage.soft_limit = limit.rlim_cur == RLIM_INFINITY ? -1 : limit.rlim_cur;
#endif
#ifdef __linux__
  // Recent procfs reports the open descriptor count as the directory size.
  // Older kernels report zero; retain enumeration for those installations.
  struct stat info{};
  if (stat("/proc/self/fd", &info) == 0 && info.st_size > 0) {
    usage.open = info.st_size;
    return usage;
  }
  if (auto* directory = opendir("/proc/self/fd")) {
    int64_t count = 0;
    errno = 0;
    while (auto* entry = readdir(directory))
      if (entry->d_name[0] != '.') ++count;
    if (errno == 0) usage.open = count - 1;  // Exclude the directory FD.
    closedir(directory);
  }
#elif defined(__APPLE__)
  int size = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, nullptr, 0);
  if (size > 0) {
    std::vector<proc_fdinfo> entries(size / sizeof(proc_fdinfo) + 64);
    int bytes = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, entries.data(),
                             entries.size() * sizeof(proc_fdinfo));
    if (bytes > 0) usage.open = bytes / sizeof(proc_fdinfo);
  }
#endif
  return usage;
}

namespace {
using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;

struct Counters {
  int64_t total = -1, idle = -1, process_us = -1, rx = -1, tx = -1;
  std::string interface;
};

#ifdef __linux__
// Measure the default interface instead of double-counting bridge/veth traffic.
std::string DefaultInterface() {
  std::ifstream routes("/proc/net/route");
  std::string line, best;
  int64_t best_metric = INT64_MAX;
  std::getline(routes, line);
  while (std::getline(routes, line)) {
    std::istringstream row(line);
    std::string name, destination, gateway, mask;
    unsigned flags;
    int64_t refs, use, metric;
    if (row >> name >> destination >> gateway >> std::hex >> flags >> std::dec
            >> refs >> use >> metric >> mask &&
        destination == "00000000" && mask == "00000000" && (flags & 1) &&
        metric < best_metric) {
      best = name;
      best_metric = metric;
    }
  }
  return best;
}

std::string ReadLinuxCpuModel() {
  std::ifstream f("/proc/cpuinfo");
  std::string line;
  while (std::getline(f, line)) {
    if (line.rfind("model name", 0) == 0 || line.rfind("Model", 0) == 0) {
      auto pos = line.find(':');
      if (pos != std::string::npos) {
        std::string val = line.substr(pos + 1);
        auto first = val.find_first_not_of(" \t");
        if (first != std::string::npos) return val.substr(first);
      }
    }
  }
  return "";
}

void ReadHostCounters(Counters& sample, Json& output) {
  std::ifstream cpu("/proc/stat");
  std::string cpu_name;
  int64_t user, nice, system, idle, wait, irq, softirq, steal;
  if (cpu >> cpu_name >> user >> nice >> system >> idle >> wait >> irq >> softirq >> steal &&
      cpu_name == "cpu") {
    sample.total = user + nice + system + idle + wait + irq + softirq + steal;
    sample.idle = idle + wait;
  }
  const long cores = sysconf(_SC_NPROCESSORS_ONLN);
  if (cores > 0) output["cpu_cores"] = cores;
  const std::string model = ReadLinuxCpuModel();
  if (!model.empty()) output["cpu_model"] = model;

  int64_t mem_total = -1, mem_avail = -1, swap_total = -1, swap_free = -1;
  std::ifstream mem("/proc/meminfo");
  std::string line;
  while (std::getline(mem, line)) {
    std::istringstream field(line);
    std::string key;
    int64_t kb;
    if (!(field >> key >> kb)) continue;
    if (key == "MemTotal:") mem_total = kb * 1024;
    else if (key == "MemAvailable:") mem_avail = kb * 1024;
    else if (key == "SwapTotal:") swap_total = kb * 1024;
    else if (key == "SwapFree:") swap_free = kb * 1024;
  }
  if (mem_total >= 0) output["memory_total_bytes"] = mem_total;
  if (mem_avail >= 0) output["memory_available_bytes"] = mem_avail;
  if (mem_total > 0 && mem_avail >= 0) {
    const int64_t used = mem_total - mem_avail;
    output["memory_used_bytes"] = used;
    output["memory_percent"] = 100.0 * double(used) / double(mem_total);
  }
  if (swap_total >= 0) {
    output["swap_total_bytes"] = swap_total;
    if (swap_free >= 0) {
      output["swap_free_bytes"] = swap_free;
      output["swap_used_bytes"] = swap_total >= swap_free ? (swap_total - swap_free) : 0;
    }
  }

  int64_t size, resident;
  const long page_size = sysconf(_SC_PAGESIZE);
  if (page_size > 0 && std::ifstream("/proc/self/statm") >> size >> resident)
    output["process_rss_bytes"] = resident * page_size;

  double uptime_sec = 0.0;
  if (std::ifstream("/proc/uptime") >> uptime_sec && uptime_sec >= 0.0) {
    output["host_uptime_seconds"] = static_cast<int64_t>(uptime_sec);
  }

  sample.interface = DefaultInterface();
  if (!sample.interface.empty()) {
    const auto path = "/sys/class/net/" + sample.interface + "/statistics/";
    int64_t rx, tx;
    if (std::ifstream(path + "rx_bytes") >> rx && std::ifstream(path + "tx_bytes") >> tx) {
      sample.rx = rx;
      sample.tx = tx;
      output["interface"] = sample.interface;
      output["rx_total_bytes"] = rx;
      output["tx_total_bytes"] = tx;
    }
  }
}
#elif defined(__APPLE__)
void ReadHostCounters(Counters& sample, Json& output) {
  const auto host = mach_host_self();
  host_cpu_load_info_data_t cpu{};
  mach_msg_type_number_t count = HOST_CPU_LOAD_INFO_COUNT;
  if (host_statistics(host, HOST_CPU_LOAD_INFO, reinterpret_cast<host_info_t>(&cpu),
                      &count) == KERN_SUCCESS) {
    sample.total = 0;
    for (auto ticks : cpu.cpu_ticks) sample.total += ticks;
    sample.idle = cpu.cpu_ticks[CPU_STATE_IDLE];
  }
  vm_statistics64_data_t vm{};
  mach_msg_type_number_t vm_count = HOST_VM_INFO64_COUNT;
  int64_t avail_bytes = -1;
  if (host_statistics64(host, HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&vm),
                        &vm_count) == KERN_SUCCESS) {
    const long page = sysconf(_SC_PAGESIZE);
    if (page > 0) {
      avail_bytes = static_cast<int64_t>(vm.free_count + vm.inactive_count) * page;
    }
  }
  mach_port_deallocate(mach_task_self(), host);

  const long cores = sysconf(_SC_NPROCESSORS_ONLN);
  if (cores > 0) output["cpu_cores"] = cores;
  char brand[128]{};
  size_t blen = sizeof(brand);
  if (sysctlbyname("machdep.cpu.brand_string", brand, &blen, nullptr, 0) == 0 && brand[0]) {
    output["cpu_model"] = std::string(brand);
  }
  uint64_t total = 0;
  size_t len = sizeof(total);
  if (sysctlbyname("hw.memsize", &total, &len, nullptr, 0) == 0) {
    output["memory_total_bytes"] = total;
    if (avail_bytes >= 0) {
      output["memory_available_bytes"] = avail_bytes;
      const int64_t used = static_cast<int64_t>(total) > avail_bytes
                               ? static_cast<int64_t>(total) - avail_bytes
                               : 0;
      output["memory_used_bytes"] = used;
      if (total > 0) output["memory_percent"] = 100.0 * double(used) / double(total);
    }
  }
  timeval boottime{};
  size_t btlen = sizeof(boottime);
  if (sysctlbyname("kern.boottime", &boottime, &btlen, nullptr, 0) == 0 && boottime.tv_sec > 0) {
    const int64_t now_s = static_cast<int64_t>(std::time(nullptr));
    if (now_s >= boottime.tv_sec) output["host_uptime_seconds"] = now_s - boottime.tv_sec;
  }
  mach_task_basic_info_data_t task{};
  count = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&task),
                &count) == KERN_SUCCESS) output["process_rss_bytes"] = task.resident_size;
}
#endif

#ifndef _WIN32
void ReadPosixSystemExtras(Json& output) {
  double loads[3] = {0.0, 0.0, 0.0};
  if (getloadavg(loads, 3) == 3) {
    output["load_1m"] = std::round(loads[0] * 100.0) / 100.0;
    output["load_5m"] = std::round(loads[1] * 100.0) / 100.0;
    output["load_15m"] = std::round(loads[2] * 100.0) / 100.0;
  }

  utsname un{};
  if (uname(&un) == 0) {
    output["hostname"] = std::string(un.nodename);
    output["os_name"] = std::string(un.sysname);
    output["kernel_release"] = std::string(un.release);
    output["arch"] = std::string(un.machine);
  }

  const char* disk_path = "/";
  struct statvfs st{};
  if (statvfs("/var/lib/crossdesk", &st) == 0 && st.f_blocks > 0) {
    disk_path = "/var/lib/crossdesk";
  } else if (statvfs("/", &st) != 0) {
    st.f_blocks = 0;
  }
  if (st.f_blocks > 0) {
    const uint64_t frsize = st.f_frsize > 0 ? st.f_frsize : st.f_bsize;
    const uint64_t total = static_cast<uint64_t>(st.f_blocks) * frsize;
    const uint64_t avail = static_cast<uint64_t>(st.f_bavail) * frsize;
    const uint64_t free_all = static_cast<uint64_t>(st.f_bfree) * frsize;
    const uint64_t used = total >= free_all ? (total - free_all) : 0;
    output["disk_mount"] = disk_path;
    output["disk_total_bytes"] = total;
    output["disk_available_bytes"] = avail;
    output["disk_used_bytes"] = used;
    if (total > 0) {
      output["disk_percent"] = 100.0 * double(used) / double(total);
    }
  }

  // Inspect active TLS certificate for SSL days remaining
  const char* cert_candidates[] = {
      "/var/lib/crossdesk/certs/api.crossdesk.cn_bundle.crt",
      "certs/api.crossdesk.cn_bundle.crt"};
  for (const char* cp : cert_candidates) {
    FILE* fp = std::fopen(cp, "r");
    if (!fp) continue;
    X509* cert = PEM_read_X509(fp, nullptr, nullptr, nullptr);
    std::fclose(fp);
    if (!cert) continue;
    int pday = 0, psec = 0;
    const ASN1_TIME* not_after = X509_get0_notAfter(cert);
    if (not_after && ASN1_TIME_diff(&pday, &psec, nullptr, not_after) == 1) {
      output["ssl_days_remaining"] = pday;
      output["ssl_seconds_remaining"] = static_cast<int64_t>(pday) * 86400 + psec;
      const std::time_t exp_t = std::time(nullptr) + static_cast<int64_t>(pday) * 86400 + psec;
      std::tm tm_val{};
      gmtime_r(&exp_t, &tm_val);
      char tbuf[32]{};
      std::strftime(tbuf, sizeof(tbuf), "%Y-%m-%d", &tm_val);
      output["ssl_expires_utc"] = std::string(tbuf);
    }
    char subj[256]{};
    X509_NAME* name = X509_get_subject_name(cert);
    if (name && X509_NAME_get_text_by_NID(name, NID_commonName, subj, sizeof(subj)) > 0) {
      output["ssl_subject"] = std::string(subj);
    }
    X509_free(cert);
    break;
  }
}
#endif
}  // namespace

nlohmann::json ServerResourceMonitor::Sample() {
  const auto now = Clock::now();
  const auto interval = now - previous_time_;
  if (previous_time_ != Clock::time_point{} && interval < std::chrono::seconds(4))
    return snapshot_;

  Counters current;
  auto data = Json::object();
#if defined(__linux__) || defined(__APPLE__)
  ReadHostCounters(current, data);
  ReadPosixSystemExtras(data);
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
    current.process_us = (int64_t(usage.ru_utime.tv_sec) + usage.ru_stime.tv_sec) * 1000000 +
                         usage.ru_utime.tv_usec + usage.ru_stime.tv_usec;
  }
#endif
  if (previous_time_ != Clock::time_point{} && interval < std::chrono::seconds(30)) {
    const double seconds = std::chrono::duration<double>(interval).count();
    if (cpu_total_ >= 0 && current.total > cpu_total_ && current.idle >= cpu_idle_ &&
        current.idle - cpu_idle_ <= current.total - cpu_total_)
      data["host_cpu_percent"] = 100.0 * (1.0 - double(current.idle - cpu_idle_) /
                                                   (current.total - cpu_total_));
    if (process_us_ >= 0 && current.process_us >= process_us_)
      data["process_cpu_percent"] = (current.process_us - process_us_) / (10000.0 * seconds);
    if (rx_ >= 0 && current.rx >= rx_ && current.tx >= tx_ &&
        current.interface == interface_) {
      data["rx_bytes_per_second"] = (current.rx - rx_) / seconds;
      data["tx_bytes_per_second"] = (current.tx - tx_) / seconds;
    }
  }
  cpu_total_ = current.total;
  cpu_idle_ = current.idle;
  process_us_ = current.process_us;
  rx_ = current.rx;
  tx_ = current.tx;
  interface_ = current.interface;
  previous_time_ = now;
  data["sampled_at"] = std::time(nullptr);
  snapshot_ = std::move(data);
  return snapshot_;
}
