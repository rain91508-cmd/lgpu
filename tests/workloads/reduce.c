// Offscreen Vulkan compute reduction demo — one partial sum per
// workgroup: N = 1,048,576 inputs (the same stream as SAXPY's x,
// compute_pattern_x) reduced by 4096 workgroups of 256 lanes using
// the shared-memory tree in reduce.comp. CPU verification replicates
// the exact per-workgroup tree order in C float and compares all
// 4096 partials exactly. Partials are written to argv[1] (default
// reduce_out.bin) and an FNV-1a 64-bit hash is printed.
//
// Shader: reduce.spv in the working directory (build with
// glslangValidator from reduce.comp).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <vulkan/vulkan.h>

#include "compute_pattern.h"

#define N 1048576u
#define WG 256u
#define NPART (N / WG)

#define CHECK(x) do { VkResult r = (x); if (r != VK_SUCCESS) { \
    fprintf(stderr, "Vulkan error %d at %s:%d\n", r, __FILE__, __LINE__); exit(1); } } while (0)

static uint32_t find_mem(VkPhysicalDevice pd, VkMemoryRequirements req, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((req.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want)
            return i;
    fprintf(stderr, "no suitable memory type\n"); exit(1);
}

static char *read_file(const char *path, size_t *out_size) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); exit(1); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *buf = malloc(n);
    if (fread(buf, 1, n, f) != (size_t)n) { fprintf(stderr, "read fail %s\n", path); exit(1); }
    fclose(f); *out_size = n; return buf;
}

static void make_host_buffer(VkDevice dev, VkPhysicalDevice pd, VkDeviceSize size,
                             VkBufferUsageFlags usage, VkBuffer *out_buf,
                             VkDeviceMemory *out_mem) {
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size, .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    CHECK(vkCreateBuffer(dev, &bci, NULL, out_buf));
    VkMemoryRequirements req; vkGetBufferMemoryRequirements(dev, *out_buf, &req);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size,
        .memoryTypeIndex = find_mem(pd, req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                             VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    CHECK(vkAllocateMemory(dev, &ai, NULL, out_mem));
    CHECK(vkBindBufferMemory(dev, *out_buf, *out_mem, 0));
}

static uint64_t fnv1a64(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h;
}

struct Push { uint32_t n; };

int main(int argc, char **argv) {
    const char *out_path = argc > 1 ? argv[1] : "reduce_out.bin";
    const VkDeviceSize in_size = (VkDeviceSize)N * sizeof(float);
    const VkDeviceSize out_size = (VkDeviceSize)NPART * sizeof(float);

    float *v_host = malloc(in_size);
    if (!v_host) { fprintf(stderr, "alloc fail\n"); return 1; }
    for (uint32_t i = 0; i < N; i++) v_host[i] = compute_pattern_x(i);

    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "lgpu-compute-reduce", .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance inst; CHECK(vkCreateInstance(&ici, NULL, &inst));

    uint32_t pd_count = 0; CHECK(vkEnumeratePhysicalDevices(inst, &pd_count, NULL));
    if (!pd_count) { fprintf(stderr, "no physical devices\n"); return 1; }
    VkPhysicalDevice *pds = malloc(pd_count * sizeof(*pds));
    CHECK(vkEnumeratePhysicalDevices(inst, &pd_count, pds));
    VkPhysicalDevice pd = pds[0];
    VkPhysicalDeviceProperties props; vkGetPhysicalDeviceProperties(pd, &props);
    printf("Device: %s | vendor 0x%x device 0x%x | API %u.%u.%u | driver %u.%u.%u\n",
           props.deviceName, props.vendorID, props.deviceID,
           VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion), VK_VERSION_PATCH(props.apiVersion),
           VK_VERSION_MAJOR(props.driverVersion), VK_VERSION_MINOR(props.driverVersion), VK_VERSION_PATCH(props.driverVersion));

    uint32_t qf_count = 0; vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_count, NULL);
    VkQueueFamilyProperties *qfs = malloc(qf_count * sizeof(*qfs));
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_count, qfs);
    uint32_t qf = UINT32_MAX;
    for (uint32_t i = 0; i < qf_count; i++)
        if (qfs[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { qf = i; break; }
    if (qf == UINT32_MAX) { fprintf(stderr, "no compute queue\n"); return 1; }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = qf, .queueCount = 1, .pQueuePriorities = &prio };
    VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci };
    VkDevice dev; CHECK(vkCreateDevice(pd, &dci, NULL, &dev));
    VkQueue queue; vkGetDeviceQueue(dev, qf, 0, &queue);

    VkBuffer inbuf, outbuf; VkDeviceMemory inmem, outmem;
    make_host_buffer(dev, pd, in_size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &inbuf, &inmem);
    make_host_buffer(dev, pd, out_size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &outbuf, &outmem);
    void *mapped;
    CHECK(vkMapMemory(dev, inmem, 0, in_size, 0, &mapped));
    memcpy(mapped, v_host, in_size); vkUnmapMemory(dev, inmem);
    CHECK(vkMapMemory(dev, outmem, 0, out_size, 0, &mapped));
    memset(mapped, 0, out_size); vkUnmapMemory(dev, outmem);

    VkDescriptorSetLayoutBinding binds[2] = {
        { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
    };
    VkDescriptorSetLayoutCreateInfo dslci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2, .pBindings = binds };
    VkDescriptorSetLayout dsl; CHECK(vkCreateDescriptorSetLayout(dev, &dslci, NULL, &dsl));
    VkDescriptorPoolSize pool_size = { .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 2 };
    VkDescriptorPoolCreateInfo dpci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &pool_size };
    VkDescriptorPool dpool; CHECK(vkCreateDescriptorPool(dev, &dpci, NULL, &dpool));
    VkDescriptorSetAllocateInfo dsai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = dpool, .descriptorSetCount = 1, .pSetLayouts = &dsl };
    VkDescriptorSet dset; CHECK(vkAllocateDescriptorSets(dev, &dsai, &dset));
    {
        VkDescriptorBufferInfo infos[2] = {
            { .buffer = inbuf, .offset = 0, .range = in_size },
            { .buffer = outbuf, .offset = 0, .range = out_size },
        };
        VkWriteDescriptorSet writes[2];
        for (int i = 0; i < 2; i++)
            writes[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = dset, .dstBinding = (uint32_t)i, .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &infos[i] };
        vkUpdateDescriptorSets(dev, 2, writes, 0, NULL);
    }

    size_t ssz; char *scode = read_file("reduce.spv", &ssz);
    VkShaderModuleCreateInfo smci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = ssz, .pCode = (uint32_t *)scode };
    VkShaderModule smod; CHECK(vkCreateShaderModule(dev, &smci, NULL, &smod));
    VkPushConstantRange pcr = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
        .offset = 0, .size = sizeof(struct Push) };
    VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &dsl,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr };
    VkPipelineLayout pl; CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &pl));
    VkPipelineShaderStageCreateInfo stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = smod, .pName = "main" };
    VkComputePipelineCreateInfo cpci2 = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = stage, .layout = pl };
    VkPipeline pipe; CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci2, NULL, &pipe));

    VkCommandPoolCreateInfo cpoolci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qf };
    VkCommandPool pool; CHECK(vkCreateCommandPool(dev, &cpoolci, NULL, &pool));
    VkCommandBufferAllocateInfo cbai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cb; CHECK(vkAllocateCommandBuffers(dev, &cbai, &cb));
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK(vkBeginCommandBuffer(cb, &cbbi));
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &dset, 0, NULL);
    struct Push push = { .n = N };
    vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cb, NPART, 1, 1);
    CHECK(vkEndCommandBuffer(cb));
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
    CHECK(vkQueueWaitIdle(queue));

    CHECK(vkMapMemory(dev, outmem, 0, out_size, 0, &mapped));
    float *partials = malloc(out_size);
    if (!partials) { fprintf(stderr, "alloc fail\n"); return 1; }
    memcpy(partials, mapped, out_size);
    vkUnmapMemory(dev, outmem);

    // CPU-verify: replicate the exact tree reduction per workgroup.
    uint32_t exact = 0, mism = 0; uint32_t first_bad = 0;
    for (uint32_t g = 0; g < NPART; g++) {
        float s[WG];
        for (uint32_t t = 0; t < WG; t++) {
            uint32_t gid = g * WG + t;
            s[t] = (gid < N) ? v_host[gid] : 0.0f;
        }
        for (uint32_t stride = 128; stride > 0; stride >>= 1)
            for (uint32_t t = 0; t < stride; t++)
                s[t] += s[t + stride];
        if (memcmp(&s[0], &partials[g], 4) == 0) { exact++; }
        else { if (!mism) first_bad = g; mism++; }
    }
    uint64_t h = fnv1a64(partials, out_size);
    printf("reduce: N=%u partials=%u hash=0x%016llx exact=%u/%u mismatches=%u",
           N, NPART, (unsigned long long)h, exact, NPART, mism);
    if (mism) printf(" first_mismatch_workgroup=%u", first_bad);
    printf("\n");
    printf("reduce verify: %s\n", mism == 0 ? "PASS" : "FAIL");

    FILE *o = fopen(out_path, "wb");
    if (!o) { fprintf(stderr, "cannot write %s\n", out_path); return 1; }
    if (fwrite(partials, 1, out_size, o) != out_size) { fprintf(stderr, "write fail %s\n", out_path); return 1; }
    fclose(o);
    printf("Wrote %s (%llu bytes)\n", out_path, (unsigned long long)out_size);
    return mism == 0 ? 0 : 2;
}
