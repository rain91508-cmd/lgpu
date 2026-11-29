// Offscreen Vulkan compute SAXPY demo — y[i] = a*x[i] + y[i] over
// N = 1,048,576 floats, dispatched as 4096 workgroups of 256.
// Inputs come from compute_pattern.h (x = stream 1, y = stream 2),
// a = 1.375f. After completion the result is CPU-verified element by
// element against the uncontracted IEEE sequence (build with
// -ffp-contract=off), written to argv[1] (default saxpy_out.bin),
// and an FNV-1a 64-bit hash of the output buffer is printed.
//
// Shader: saxpy.spv in the working directory (build with
// glslangValidator from saxpy.comp).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#include <vulkan/vulkan.h>

#include "compute_pattern.h"

#define N 1048576u
#define WG 256u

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

// Ordered-integer ULP distance between two floats.
static uint32_t ulp_distance(float a, float b) {
    int32_t ia, ib;
    memcpy(&ia, &a, 4); memcpy(&ib, &b, 4);
    int64_t oa = ia < 0 ? (int64_t)INT32_MIN - ia : ia;
    int64_t ob = ib < 0 ? (int64_t)INT32_MIN - ib : ib;
    int64_t d = oa - ob; if (d < 0) d = -d;
    return (uint32_t)d;
}

struct Push { float a; uint32_t n; };

int main(int argc, char **argv) {
    const char *out_path = argc > 1 ? argv[1] : "saxpy_out.bin";
    const float a = 1.375f;
    const VkDeviceSize buf_size = (VkDeviceSize)N * sizeof(float);

    float *x_host = malloc(buf_size);
    float *y_orig = malloc(buf_size);
    if (!x_host || !y_orig) { fprintf(stderr, "alloc fail\n"); return 1; }
    for (uint32_t i = 0; i < N; i++) {
        x_host[i] = compute_pattern_x(i);
        y_orig[i] = compute_pattern_y(i);
    }

    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "lgpu-compute-saxpy", .apiVersion = VK_API_VERSION_1_3 };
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

    VkBuffer xbuf, ybuf; VkDeviceMemory xmem, ymem;
    make_host_buffer(dev, pd, buf_size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &xbuf, &xmem);
    make_host_buffer(dev, pd, buf_size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &ybuf, &ymem);
    void *mapped;
    CHECK(vkMapMemory(dev, xmem, 0, buf_size, 0, &mapped));
    memcpy(mapped, x_host, buf_size); vkUnmapMemory(dev, xmem);
    CHECK(vkMapMemory(dev, ymem, 0, buf_size, 0, &mapped));
    memcpy(mapped, y_orig, buf_size); vkUnmapMemory(dev, ymem);

    // --- descriptor set layout / pool / set ---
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
            { .buffer = xbuf, .offset = 0, .range = buf_size },
            { .buffer = ybuf, .offset = 0, .range = buf_size },
        };
        VkWriteDescriptorSet writes[2];
        for (int i = 0; i < 2; i++)
            writes[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = dset, .dstBinding = (uint32_t)i, .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &infos[i] };
        vkUpdateDescriptorSets(dev, 2, writes, 0, NULL);
    }

    // --- compute pipeline ---
    size_t ssz; char *scode = read_file("saxpy.spv", &ssz);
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

    // --- command buffer: dispatch ---
    VkCommandPoolCreateInfo cpoolci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qf };
    VkCommandPool pool; CHECK(vkCreateCommandPool(dev, &cpoolci, NULL, &pool));
    VkCommandBufferAllocateInfo cbai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cb; CHECK(vkAllocateCommandBuffers(dev, &cbai, &cb));
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK(vkBeginCommandBuffer(cb, &cbbi));
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &dset, 0, NULL);
    struct Push push = { .a = a, .n = N };
    vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cb, N / WG, 1, 1);
    CHECK(vkEndCommandBuffer(cb));
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
    CHECK(vkQueueWaitIdle(queue));

    // --- read back, verify, hash, write ---
    CHECK(vkMapMemory(dev, ymem, 0, buf_size, 0, &mapped));
    float *y_out = malloc(buf_size);
    if (!y_out) { fprintf(stderr, "alloc fail\n"); return 1; }
    memcpy(y_out, mapped, buf_size);
    vkUnmapMemory(dev, ymem);

    uint32_t exact = 0, mism = 0; uint32_t max_ulp = 0; uint32_t first_bad = 0;
    for (uint32_t i = 0; i < N; i++) {
        float prod = a * x_host[i];          // uncontracted: separate mul
        float expected = prod + y_orig[i];   // then add (build -ffp-contract=off)
        if (memcmp(&expected, &y_out[i], 4) == 0) { exact++; }
        else {
            if (!mism) first_bad = i;
            mism++;
            uint32_t d = ulp_distance(expected, y_out[i]);
            if (d > max_ulp) max_ulp = d;
        }
    }
    uint64_t h = fnv1a64(y_out, buf_size);
    printf("saxpy: N=%u a=%f hash=0x%016llx exact=%u/%u mismatches=%u max_ulp=%u",
           N, (double)a, (unsigned long long)h, exact, N, mism, max_ulp);
    if (mism) printf(" first_mismatch_index=%u", first_bad);
    printf("\n");
    printf("saxpy verify: %s\n", mism == 0 ? "PASS" : "FAIL");

    FILE *o = fopen(out_path, "wb");
    if (!o) { fprintf(stderr, "cannot write %s\n", out_path); return 1; }
    if (fwrite(y_out, 1, buf_size, o) != buf_size) { fprintf(stderr, "write fail %s\n", out_path); return 1; }
    fclose(o);
    printf("Wrote %s (%llu bytes)\n", out_path, (unsigned long long)buf_size);
    return mism == 0 ? 0 : 2;
}
