/* SPDX-License-Identifier: BSD-2-Clause */
#define _GNU_SOURCE

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

static void hold(void)
{
    for (;;) {
        sleep(60);
    }
}

static void fail(const char *message)
{
    fprintf(stderr, "Mass Storage: %s\n", message);
    hold();
}

static void write_attr(const char *path, const char *value)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        perror(path);
        fail("cannot open gadget attribute");
    }
    size_t size = strlen(value);
    ssize_t written = write(fd, value, size);
    if (written < 0 || (size_t)written != size) {
        perror(path);
        close(fd);
        fail("cannot set gadget attribute");
    }
    if (close(fd) < 0) {
        perror(path);
        fail("cannot close gadget attribute");
    }
}

static void make_dir(const char *path)
{
    if (mkdir(path, 0755) < 0) {
        perror(path);
        fail("cannot create gadget directory");
    }
}

static bool find_ufs(char name[NAME_MAX + 1])
{
    DIR *dir = opendir("/sys/class/block");
    if (!dir) {
        return false;
    }
    struct dirent *entry;
    bool found = false;
    while ((entry = readdir(dir))) {
        char path[PATH_MAX], resolved[PATH_MAX], partition[PATH_MAX];

        if (strncmp(entry->d_name, "sd", 2) != 0) {
            continue;
        }
        snprintf(path, sizeof(path), "/sys/class/block/%s", entry->d_name);
        snprintf(partition, sizeof(partition), "/sys/class/block/%s/partition", entry->d_name);
        if (access(partition, F_OK) == 0 || !realpath(path, resolved) ||
            !strstr(resolved, "/1d84000.ufshc/")) {
            continue;
        }

        /* The SCSI device immediately before /block/ ends in :LUN. */
        char *block = strstr(resolved, "/block/");
        if (!block || block - resolved < 2 || strncmp(block - 2, ":0", 2) != 0) {
            continue;
        }
        if (found) {
            fail("multiple UFS LUN 0 matches");
        }
        strcpy(name, entry->d_name);
        found = true;
    }
    closedir(dir);
    return found;
}

static bool find_udc(char name[NAME_MAX + 1])
{
    DIR *dir = opendir("/sys/class/udc");
    if (!dir) {
        return false;
    }
    struct dirent *entry;
    bool found = false;
    while ((entry = readdir(dir))) {
        char path[PATH_MAX], resolved[PATH_MAX];
        if (entry->d_name[0] == '.') {
            continue;
        }
        snprintf(path, sizeof(path), "/sys/class/udc/%s", entry->d_name);
        if (realpath(path, resolved) &&
            (strstr(resolved, "/a600000.usb/") || strstr(resolved, "/a600000.dwc3/"))) {
            if (found) {
                fail("multiple primary UDC matches");
            }
            strcpy(name, entry->d_name);
            found = true;
        }
    }
    closedir(dir);
    return found;
}

int main(void)
{
    static const char lun_ro[] = "functions/mass_storage.0/lun.0/ro";
    char disk[NAME_MAX + 1], udc[NAME_MAX + 1];
    char path[PATH_MAX], udc_value[NAME_MAX + 2];
    unsigned int major_number, minor_number, sector_size, read_only;
    bool disk_found = false, udc_found = false;

    if (mount("tmpfs", "/dev", "tmpfs", 0, "mode=0755") == 0) {
        mknod("/dev/console", S_IFCHR | 0600, makedev(5, 1));
    }
    int console = open("/dev/console", O_RDWR | O_NOCTTY);
    if (console >= 0) {
        dup2(console, STDIN_FILENO);
        dup2(console, STDOUT_FILENO);
        dup2(console, STDERR_FILENO);
        if (console > STDERR_FILENO) {
            close(console);
        }
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    puts("elish Mass Storage (external initramfs)");
    if (mount("sysfs", "/sys", "sysfs", 0, NULL) < 0 ||
        mount("configfs", "/sys/kernel/config", "configfs", 0, NULL) < 0) {
        perror("mount");
        fail("sysfs or configfs unavailable");
    }

    for (unsigned int attempt = 0; attempt < 45; attempt++) {
        disk_found = find_ufs(disk);
        udc_found = find_udc(udc);
        if (disk_found && udc_found) {
            break;
        }
        if (attempt % 10 == 0) {
            printf("Waiting (%us): UFS LUN 0 %s, USB controller %s\n",
                   attempt, disk_found ? disk : "pending", udc_found ? udc : "pending");
        }
        sleep(1);
    }
    printf("UFS LUN 0: %s; USB device controller: %s\n",
           disk_found ? disk : "missing", udc_found ? udc : "missing");
    if (!disk_found || !udc_found) {
        fail("storage or USB probe did not finish");
    }

    snprintf(path, sizeof(path), "/sys/class/block/%s/queue/logical_block_size", disk);
    FILE *attr = fopen(path, "r");
    if (!attr || fscanf(attr, "%u", &sector_size) != 1 || sector_size != 4096) {
        fail("expected a 4096-byte UFS logical sector");
    }
    fclose(attr);
    snprintf(path, sizeof(path), "/sys/class/block/%s/dev", disk);
    attr = fopen(path, "r");
    if (!attr || fscanf(attr, "%u:%u", &major_number, &minor_number) != 2) {
        fail("could not read the UFS device number");
    }
    fclose(attr);
    if (mknod("/dev/elish-ufs", S_IFBLK | 0600, makedev(major_number, minor_number)) < 0) {
        perror("mknod");
        fail("cannot open the UFS user LUN");
    }

    if (chdir("/sys/kernel/config/usb_gadget") < 0) {
        fail("USB gadget configfs unavailable");
    }
    make_dir("elish");
    if (chdir("elish") < 0) {
        fail("cannot enter gadget directory");
    }
    // Reuse the USB IDs from Linux Simple Mass Storage.
    write_attr("idVendor", "0x05f9\n");
    write_attr("idProduct", "0x1234\n");
    make_dir("strings/0x409");
    write_attr("strings/0x409/product", "Xiaomi Pad 5 Pro UFS\n");
    make_dir("configs/c.1");
    make_dir("functions/mass_storage.0");
    // The UFS media is fixed even though the USB connection can be unplugged.
    write_attr("functions/mass_storage.0/lun.0/removable", "0\n");
    write_attr(lun_ro, "0\n");
    write_attr("functions/mass_storage.0/lun.0/file", "/dev/elish-ufs\n");
    // The gadget may fall back to read-only when it opens the backing device.
    attr = fopen(lun_ro, "r");
    if (!attr || fscanf(attr, "%u", &read_only) != 1 || read_only != 0) {
        fail("UFS user LUN did not open for writing");
    }
    fclose(attr);
    if (symlink("functions/mass_storage.0", "configs/c.1/mass_storage.0") < 0) {
        perror("symlink");
        fail("cannot attach the Mass Storage function");
    }
    snprintf(udc_value, sizeof(udc_value), "%s\n", udc);
    write_attr("UDC", udc_value);
    puts("UFS user LUN exported read/write, 4096 bytes per logical sector.");
    hold();
}
