#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>

#define MAX_LINE 1024
#define MAX_DEVICES 256
#define CONFIG_FILE "driver_config.txt"

typedef struct {
    char vendor_id[16];
    char device_id[16];
    char device_name[256];
    char driver_name[128];
    char driver_version[64];
    char update_url[512];
} HardwareDevice;

// Function to check if running as root
int check_root() {
    if (geteuid() != 0) {
        printf("Warning: This program should be run as root for driver updates.\n");
        printf("Some features may not work correctly.\n\n");
        return 0;
    }
    return 1;
}

// Function to execute system command and capture output
int exec_cmd(const char *cmd, char *output, size_t size) {
    FILE *fp = popen(cmd, "r");
    if (fp == NULL) {
        return -1;
    }
    
    size_t pos = 0;
    while (fgets(output + pos, size - pos, fp) != NULL) {
        pos = strlen(output);
        if (pos >= size - 1) break;
    }
    
    return pclose(fp);
}

// Function to scan PCI devices
int scan_hardware(HardwareDevice *devices, int *count) {
    FILE *fp;
    char line[MAX_LINE];
    char cmd[512];
    
    printf("Scanning hardware devices...\n\n");
    
    *count = 0;
    
    // Use lspci to get device information
    fp = popen("lspci -nn", "r");
    if (fp == NULL) {
        fprintf(stderr, "Error: Could not execute lspci command.\n");
        fprintf(stderr, "Please install pciutils: sudo apt-get install pciutils\n");
        return -1;
    }
    
    while (fgets(line, sizeof(line), fp) != NULL && *count < MAX_DEVICES) {
        char *vendor_start, *device_start;
        
        // Parse vendor and device IDs from format [xxxx:yyyy]
        vendor_start = strchr(line, '[');
        if (vendor_start != NULL) {
            vendor_start++;
            device_start = strchr(vendor_start, ':');
            if (device_start != NULL) {
                char *end = strchr(device_start, ']');
                if (end != NULL) {
                    // Extract vendor ID
                    strncpy(devices[*count].vendor_id, vendor_start, 
                            device_start - vendor_start);
                    devices[*count].vendor_id[device_start - vendor_start] = '\0';
                    
                    // Extract device ID
                    device_start++;
                    strncpy(devices[*count].device_id, device_start, 
                            end - device_start);
                    devices[*count].device_id[end - device_start] = '\0';
                    
                    // Extract device name (everything before the bracket)
                    char *bracket = strchr(line, '[');
                    if (bracket != NULL) {
                        size_t name_len = bracket - line - 1;
                        if (name_len > sizeof(devices[*count].device_name) - 1) {
                            name_len = sizeof(devices[*count].device_name) - 1;
                        }
                        strncpy(devices[*count].device_name, line, name_len);
                        devices[*count].device_name[name_len] = '\0';
                        
                        // Trim trailing spaces
                        while (name_len > 0 && 
                               devices[*count].device_name[name_len-1] == ' ') {
                            devices[*count].device_name[--name_len] = '\0';
                        }
                    }
                    
                    // Get driver information
                    snprintf(cmd, sizeof(cmd), 
                             "lspci -k -s %s | grep 'Kernel driver in use' | "
                             "cut -d ':' -f 2 | xargs", 
                             line);
                    
                    FILE *driver_fp = popen(cmd, "r");
                    if (driver_fp != NULL) {
                        if (fgets(devices[*count].driver_name, 
                                  sizeof(devices[*count].driver_name), 
                                  driver_fp) != NULL) {
                            // Remove newline
                            devices[*count].driver_name[strcspn(
                                devices[*count].driver_name, "\n")] = 0;
                        } else {
                            strcpy(devices[*count].driver_name, "none");
                        }
                        pclose(driver_fp);
                    }
                    
                    // Try to get driver version from modinfo
                    if (strcmp(devices[*count].driver_name, "none") != 0) {
                        snprintf(cmd, sizeof(cmd), 
                                 "modinfo %s 2>/dev/null | grep '^version:' | "
                                 "awk '{print $2}'", 
                                 devices[*count].driver_name);
                        
                        FILE *ver_fp = popen(cmd, "r");
                        if (ver_fp != NULL) {
                            if (fgets(devices[*count].driver_version, 
                                      sizeof(devices[*count].driver_version), 
                                      ver_fp) != NULL) {
                                devices[*count].driver_version[strcspn(
                                    devices[*count].driver_version, "\n")] = 0;
                            } else {
                                strcpy(devices[*count].driver_version, "unknown");
                            }
                            pclose(ver_fp);
                        }
                    } else {
                        strcpy(devices[*count].driver_version, "N/A");
                    }
                    
                    devices[*count].update_url[0] = '\0';
                    (*count)++;
                }
            }
        }
    }
    
    pclose(fp);
    return 0;
}

// Function to load driver URLs from config file
int load_config(HardwareDevice *devices, int count) {
    FILE *fp = fopen(CONFIG_FILE, "r");
    char line[MAX_LINE];
    
    if (fp == NULL) {
        printf("Config file '%s' not found. Will create a template.\n", 
               CONFIG_FILE);
        return -1;
    }
    
    printf("Loading driver configuration from %s...\n\n", CONFIG_FILE);
    
    while (fgets(line, sizeof(line), fp) != NULL) {
        // Skip comments and empty lines
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') {
            continue;
        }
        
        char vendor[16], device[16], url[512];
        
        // Parse format: vendor_id:device_id|URL
        if (sscanf(line, "%15[^:]:%15[^|]|%511[^\n]", vendor, device, url) == 3) {
            // Find matching device and add URL
            for (int i = 0; i < count; i++) {
                if (strcmp(devices[i].vendor_id, vendor) == 0 && 
                    strcmp(devices[i].device_id, device) == 0) {
                    strncpy(devices[i].update_url, url, 
                            sizeof(devices[i].update_url) - 1);
                    devices[i].update_url[sizeof(devices[i].update_url) - 1] = '\0';
                    break;
                }
            }
        }
    }
    
    fclose(fp);
    return 0;
}

// Function to create a template config file
void create_config_template(HardwareDevice *devices, int count) {
    FILE *fp = fopen(CONFIG_FILE, "w");
    if (fp == NULL) {
        fprintf(stderr, "Error: Could not create config file.\n");
        return;
    }
    
    fprintf(fp, "# Linux Driver Update Configuration File\n");
    fprintf(fp, "# Format: vendor_id:device_id|URL\n");
    fprintf(fp, "# Lines starting with # are comments\n");
    fprintf(fp, "#\n");
    fprintf(fp, "# Edit this file to add driver download URLs for your hardware\n");
    fprintf(fp, "# You can find vendor and device IDs from the hardware scan\n\n");
    
    fprintf(fp, "# Example entries (replace with actual URLs):\n");
    fprintf(fp, "# 8086:1234|https://downloadcenter.intel.com/download/12345\n");
    fprintf(fp, "# 10de:5678|https://www.nvidia.com/Download/driverResults.aspx\n\n");
    
    fprintf(fp, "# Detected hardware on this system:\n");
    for (int i = 0; i < count; i++) {
        fprintf(fp, "# %s:%s | %s (driver: %s)\n", 
                devices[i].vendor_id, 
                devices[i].device_id,
                devices[i].device_name,
                devices[i].driver_name);
        fprintf(fp, "%s:%s|\n", 
                devices[i].vendor_id, 
                devices[i].device_id);
    }
    
    fclose(fp);
    printf("Created template configuration file: %s\n", CONFIG_FILE);
    printf("Please edit this file to add driver download URLs.\n\n");
}

// Function to download and install driver
int update_driver(HardwareDevice *device) {
    char cmd[1024];
    int result;
    
    printf("\nAttempting to download driver from:\n%s\n", device->update_url);
    
    // Create temporary directory
    system("mkdir -p /tmp/driver_update");
    
    // Download the driver
    snprintf(cmd, sizeof(cmd), 
             "cd /tmp/driver_update && wget -q --show-progress '%s'", 
             device->update_url);
    
    printf("Downloading...\n");
    result = system(cmd);
    
    if (result != 0) {
        fprintf(stderr, "Error: Download failed.\n");
        return -1;
    }
    
    printf("\nDownload completed.\n");
    printf("NOTE: Automatic installation is not implemented for safety reasons.\n");
    printf("Please manually install the driver from: /tmp/driver_update/\n");
    printf("Refer to the driver documentation for installation instructions.\n");
    
    return 0;
}

// Display device information and prompt for update
void display_and_prompt(HardwareDevice *devices, int count) {
    printf("\n========================================\n");
    printf("Hardware Devices Found: %d\n", count);
    printf("========================================\n\n");
    
    for (int i = 0; i < count; i++) {
        printf("Device %d:\n", i + 1);
        printf("  Name: %s\n", devices[i].device_name);
        printf("  Vendor:Device ID: %s:%s\n", 
               devices[i].vendor_id, devices[i].device_id);
        printf("  Current Driver: %s\n", devices[i].driver_name);
        printf("  Driver Version: %s\n", devices[i].driver_version);
        
        if (strlen(devices[i].update_url) > 0) {
            printf("  Update URL: %s\n", devices[i].update_url);
            printf("  Update available!\n");
            
            printf("\n  Would you like to update this driver? (y/n): ");
            char response[10];
            if (fgets(response, sizeof(response), stdin) != NULL) {
                if (response[0] == 'y' || response[0] == 'Y') {
                    update_driver(&devices[i]);
                } else {
                    printf("  Skipping update for this device.\n");
                }
            }
        } else {
            printf("  No update URL configured.\n");
        }
        
        printf("\n");
    }
}

int main(int argc, char *argv[]) {
    HardwareDevice devices[MAX_DEVICES];
    int device_count = 0;
    
    printf("========================================\n");
    printf("Linux Hardware & Driver Manager\n");
    printf("========================================\n\n");
    
    check_root();
    
    // Scan hardware
    if (scan_hardware(devices, &device_count) != 0) {
        return 1;
    }
    
    printf("Found %d hardware devices.\n\n", device_count);
    
    // Load or create config file
    if (load_config(devices, device_count) != 0) {
        create_config_template(devices, device_count);
        printf("\nPlease edit %s and run this program again.\n", CONFIG_FILE);
        return 0;
    }
    
    // Display devices and prompt for updates
    display_and_prompt(devices, device_count);
    
    printf("\n========================================\n");
    printf("Driver update check complete.\n");
    printf("========================================\n");
    
    return 0;
}


