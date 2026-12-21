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

#define UFS_DEVICE "/dev/elish-ufs"
#define USB_CONFIG "configs/c.1"
#define TCM_FUNCTION "functions/tcm.target"
#define TCM_HBA "/sys/kernel/config/target/core/iblock_0"
#define TCM_DEVICE TCM_HBA "/elish-ufs"
#define TCM_FABRIC "/sys/kernel/config/target/usb_gadget"
#define TCM_NAA "naa.1234567890"
#define TCM_PORT TCM_FABRIC "/" TCM_NAA
#define TCM_TPG TCM_PORT "/tpgt_1"
#define TCM_LUN TCM_TPG "/lun/lun_0"
#define TCM_LUN_LINK TCM_LUN "/virtual_scsi_port"
#define TCM_CONFIG_LINK USB_CONFIG "/target"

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

static bool set_attr(const char *path, const char *value)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        perror(path);
        return false;
    }
    size_t size = strlen(value);
    ssize_t written = write(fd, value, size);
    if (written < 0) {
        perror(path);
    } else if ((size_t)written != size) {
        fprintf(stderr, "Mass Storage: short write to %s\n", path);
    }
    if (close(fd) < 0) {
        perror(path);
        return false;
    }
    return written >= 0 && (size_t)written == size;
}

static void write_attr(const char *path, const char *value)
{
    if (!set_attr(path, value)) {
        fail("cannot set gadget attribute");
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

/* Use Linux Simple Mass Storage's target-core setup for the selected UFS LUN. */
static bool start_tcm(const char *udc_value)
{
    static const char *const dirs[] = {
        TCM_FUNCTION, TCM_HBA, TCM_DEVICE, TCM_FABRIC, TCM_PORT, TCM_TPG, TCM_LUN,
    };
    size_t created = 0;

    for (; created < sizeof(dirs) / sizeof(dirs[0]); created++) {
        if (mkdir(dirs[created], 0755) < 0) {
            perror(dirs[created]);
            goto remove_dirs;
        }
    }

    if (!set_attr(TCM_DEVICE "/control", "udev_path=" UFS_DEVICE ",readonly=0\n") ||
        !set_attr(TCM_DEVICE "/enable", "1\n") ||
        !set_attr(TCM_TPG "/nexus", TCM_NAA "\n")) {
        goto remove_dirs;
    }
    if (symlink(TCM_DEVICE, TCM_LUN_LINK) < 0) {
        perror(TCM_LUN_LINK);
        goto remove_dirs;
    }
    if (!set_attr(TCM_TPG "/enable", "1\n")) {
        goto unlink_lun;
    }
    if (symlink(TCM_FUNCTION, TCM_CONFIG_LINK) < 0) {
        perror(TCM_CONFIG_LINK);
    } else {
        if (set_attr("UDC", udc_value)) {
            return true;
        }
        if (unlink(TCM_CONFIG_LINK) < 0) {
            perror(TCM_CONFIG_LINK);
            fail("cannot detach the TCM USB function");
        }
    }
    write_attr(TCM_TPG "/enable", "0\n");

unlink_lun:
    if (unlink(TCM_LUN_LINK) < 0) {
        perror(TCM_LUN_LINK);
        fail("cannot unlink the TCM LUN");
    }
remove_dirs:
    // Release iblock's exclusive claim before opening the same disk via BOT.
    while (created != 0) {
        const char *path = dirs[--created];
        if (rmdir(path) < 0) {
            perror(path);
            fail("cannot remove the incomplete TCM configuration");
        }
    }
    return false;
}

static void start_bot(const char *udc_value)
{
    static const char lun_ro[] = "functions/mass_storage.0/lun.0/ro";
    unsigned int read_only;

    make_dir("functions/mass_storage.0");
    // The UFS media is fixed even though the USB connection can be unplugged.
    write_attr("functions/mass_storage.0/lun.0/removable", "0\n");
    write_attr(lun_ro, "0\n");
    write_attr("functions/mass_storage.0/lun.0/file", UFS_DEVICE "\n");
    // The gadget may fall back to read-only when it opens the backing device.
    FILE *attr = fopen(lun_ro, "r");
    if (!attr || fscanf(attr, "%u", &read_only) != 1 || read_only != 0) {
        fail("UFS user LUN did not open for writing");
    }
    fclose(attr);
    if (symlink("functions/mass_storage.0", USB_CONFIG "/mass_storage.0") < 0) {
        perror("symlink");
        fail("cannot attach the Mass Storage function");
    }
    write_attr("UDC", udc_value);
}

int main(void)
{
    char disk[NAME_MAX + 1], udc[NAME_MAX + 1];
    char path[PATH_MAX], udc_value[NAME_MAX + 2];
    unsigned int major_number, minor_number, sector_size;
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
    if (mknod(UFS_DEVICE, S_IFBLK | 0600, makedev(major_number, minor_number)) < 0) {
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
    make_dir(USB_CONFIG);
    snprintf(udc_value, sizeof(udc_value), "%s\n", udc);
    if (start_tcm(udc_value)) {
        puts("UFS user LUN exported read/write via TCM/iblock (UAS/BOT), 4096-byte sectors.");
    } else {
        puts("TCM setup failed, falling back to fixed-disk BOT.");
        start_bot(udc_value);
        puts("UFS user LUN exported read/write via BOT, 4096-byte sectors.");
    }
    hold();
}
