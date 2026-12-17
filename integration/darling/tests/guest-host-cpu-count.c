/* CoreGraphics queries the host's logical CPU count during startup. */
#include <mach/host_info.h>
#include <mach/mach.h>
#include <stdio.h>
#include <sys/sysctl.h>
#include <unistd.h>

int main(void)
{
	alarm(8);
	host_basic_info_data_t info;
	mach_msg_type_number_t count = HOST_BASIC_INFO_COUNT;
	host_t host = mach_host_self();
	kern_return_t status = host_info(host, HOST_BASIC_INFO, (host_info_t)&info, &count);
	mach_port_deallocate(mach_task_self(), host);
	if (status != KERN_SUCCESS || count != HOST_BASIC_INFO_COUNT) {
		fprintf(stderr, "host_info failed: status=%#x count=%u\n", status, count);
		return 1;
	}
	if (info.avail_cpus < 1 || info.avail_cpus > info.max_cpus ||
	    info.logical_cpu != info.avail_cpus || info.logical_cpu_max != info.max_cpus ||
	    info.physical_cpu < 1 || info.physical_cpu > info.logical_cpu ||
	    info.physical_cpu_max < info.physical_cpu || info.physical_cpu_max > info.logical_cpu_max) {
		fprintf(stderr, "inconsistent host CPU topology: available=%d max=%d logical=%d/%d physical=%d/%d\n",
		        info.avail_cpus, info.max_cpus, info.logical_cpu, info.logical_cpu_max,
		        info.physical_cpu, info.physical_cpu_max);
		return 2;
	}
	int logical_max = 0;
	size_t size = sizeof(logical_max);
	if (sysctlbyname("hw.logicalcpu_max", &logical_max, &size, NULL, 0) != 0) {
		perror("hw.logicalcpu_max");
		return 3;
	}
	if (size != sizeof(logical_max) || logical_max != info.logical_cpu_max) {
		fprintf(stderr, "logical CPU mismatch: sysctl=%d host_info=%d\n", logical_max, info.logical_cpu_max);
		return 4;
	}
	alarm(0);
	printf("DARWIN_HOST_CPU_COUNT_OK online=%d configured=%d\n", info.logical_cpu, logical_max);
	return 0;
}
