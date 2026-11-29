// Offscreen Vulkan ray-query demo — builds a small BVH scene (2 BLAS,
// 4 TLAS instances) with vkCmdBuildAccelerationStructuresKHR and shades
// every pixel with a fragment-shader ray query (primary closest-hit +
// shadow any-hit). Renders to an image, copies back, writes a PNG.
// Deterministic: fixed scene, camera, and light; no time, no randomness.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include <vulkan/vulkan.h>

#define W 800
#define H 600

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

/* ---- acceleration-structure entry points (via vkGetDeviceProcAddr) ---- */
static PFN_vkCreateAccelerationStructureKHR pCreateAS;
static PFN_vkGetAccelerationStructureBuildSizesKHR pGetASBuildSizes;
static PFN_vkCmdBuildAccelerationStructuresKHR pCmdBuildAS;
static PFN_vkGetAccelerationStructureDeviceAddressKHR pGetASAddr;

/* ---- generic buffer helper ---- */
typedef struct { VkBuffer buf; VkDeviceMemory mem; VkDeviceAddress addr; void *mapped; } Buf;

static VkDevice g_dev;
static VkPhysicalDevice g_pd;

static Buf make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags props) {
    Buf b = { 0 };
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size, .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    CHECK(vkCreateBuffer(g_dev, &bci, NULL, &b.buf));
    VkMemoryRequirements req; vkGetBufferMemoryRequirements(g_dev, b.buf, &req);
    VkMemoryAllocateFlagsInfo afi = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
        .flags = (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) ? VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT : 0 };
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) ? &afi : NULL,
        .allocationSize = req.size, .memoryTypeIndex = find_mem(g_pd, req, props) };
    CHECK(vkAllocateMemory(g_dev, &ai, NULL, &b.mem));
    CHECK(vkBindBufferMemory(g_dev, b.buf, b.mem, 0));
    if (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) {
        VkBufferDeviceAddressInfo bdai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = b.buf };
        b.addr = vkGetBufferDeviceAddress(g_dev, &bdai);
    }
    return b;
}

/* ---- scene (object space) ---- */
static const float tri_verts[] = {          /* BLAS 0: one triangle, XY plane */
    -0.85f, -0.65f, 0.0f,   0.85f, -0.65f, 0.0f,   0.0f, 0.95f, 0.0f };
static const float quad_verts[] = {         /* BLAS 1: quad in XZ plane, 2 triangles */
    -2.4f, 0.0f, -2.4f,   2.4f, 0.0f, -2.4f,   2.4f, 0.0f, 2.4f,
    -2.4f, 0.0f, -2.4f,   2.4f, 0.0f,  2.4f,  -2.4f, 0.0f, 2.4f };
/* SSBO copy: tri floats [0..8], quad floats [9..26] (shader uses base 0 / 9) */
static const VkTransformMatrixKHR inst_xform[4] = {
    /* 0: tri, rotY(+35deg), t=(-1.05, 0.15, -0.90) */
    { .matrix = {{ 0.81915204f, 0.0f,  0.57357644f, -1.05f },
                 { 0.0f,        1.0f,  0.0f,         0.15f },
                 {-0.57357644f, 0.0f,  0.81915204f, -0.90f }} },
    /* 1: ground quad, identity, t=(0, -1.05, 0) */
    { .matrix = {{ 1.0f, 0.0f, 0.0f,  0.0f  },
                 { 0.0f, 1.0f, 0.0f, -1.05f },
                 { 0.0f, 0.0f, 1.0f,  0.0f  }} },
    /* 2: overhead quad, 0.42 * rotY(30deg), t=(0.35, 1.15, -0.55) */
    { .matrix = {{ 0.36373067f, 0.0f, 0.21f,        0.35f },
                 { 0.0f,        0.42f, 0.0f,        1.15f },
                 {-0.21f,       0.0f, 0.36373067f, -0.55f }} },
    /* 3: tri, 0.7 * rotY(-50deg), t=(1.15, -0.05, -1.40) */
    { .matrix = {{ 0.44995133f, 0.0f, -0.53623111f,  1.15f },
                 { 0.0f,        0.7f,  0.0f,        -0.05f },
                 { 0.53623111f, 0.0f,  0.44995133f, -1.40f }} },
};
static const uint32_t inst_blas[4] = { 0, 1, 1, 0 };

typedef struct { VkAccelerationStructureKHR as; Buf storage; Buf scratch; VkDeviceAddress addr; } AS;

/* BLAS build infos are recorded in main's command buffer via these globals.
 * The geometry structs must live here too: BuildGeometryInfo.pGeometries is
 * dereferenced at vkCmdBuildAccelerationStructuresKHR time, in main. */
static VkAccelerationStructureBuildGeometryInfoKHR g_blas_info[2];
static VkAccelerationStructureBuildRangeInfoKHR g_blas_range[2];
static VkAccelerationStructureGeometryKHR g_blas_geom[2];
static VkAccelerationStructureGeometryTrianglesDataKHR g_blas_tri[2];
static int g_blas_count = 0;

static AS build_blas_triangles(const float *verts, uint32_t tri_count) {
    VkDeviceSize vsize = (VkDeviceSize)tri_count * 9 * sizeof(float);
    Buf vb = make_buffer(vsize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                                VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(vkMapMemory(g_dev, vb.mem, 0, vsize, 0, &vb.mapped));
    memcpy(vb.mapped, verts, vsize); vkUnmapMemory(g_dev, vb.mem);

    int slot = g_blas_count;
    g_blas_tri[slot] = (VkAccelerationStructureGeometryTrianglesDataKHR){
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
        .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT, .vertexData = { .deviceAddress = vb.addr },
        .vertexStride = 12, .maxVertex = tri_count * 3 - 1, .indexType = VK_INDEX_TYPE_NONE_KHR };
    g_blas_geom[slot] = (VkAccelerationStructureGeometryKHR){
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
        .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR, .geometry = { .triangles = g_blas_tri[slot] },
        .flags = VK_GEOMETRY_OPAQUE_BIT_KHR };
    VkAccelerationStructureGeometryKHR *geom = &g_blas_geom[slot];
    VkAccelerationStructureBuildGeometryInfoKHR info = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
        .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
        .flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR,
        .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
        .geometryCount = 1, .pGeometries = geom };
    VkAccelerationStructureBuildSizesInfoKHR sizes = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
    pGetASBuildSizes(g_dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &tri_count, &sizes);

    AS out = { 0 };
    out.storage = make_buffer(sizes.accelerationStructureSize,
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkAccelerationStructureCreateInfoKHR asci = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
        .buffer = out.storage.buf, .offset = 0, .size = sizes.accelerationStructureSize,
        .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR };
    CHECK(pCreateAS(g_dev, &asci, NULL, &out.as));
    VkAccelerationStructureDeviceAddressInfoKHR dai = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, .accelerationStructure = out.as };
    out.addr = pGetASAddr(g_dev, &dai);
    out.scratch = make_buffer(sizes.buildScratchSize,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    g_blas_count++;
    info.dstAccelerationStructure = out.as;
    info.scratchData.deviceAddress = out.scratch.addr;
    g_blas_info[slot] = info;
    g_blas_range[slot] = (VkAccelerationStructureBuildRangeInfoKHR){
        .primitiveCount = tri_count, .primitiveOffset = 0, .firstVertex = 0, .transformOffset = 0 };
    return out;
}

int main(int argc, char **argv) {
    const char *out_png = argc > 1 ? argv[1] : "rtquery.png";

    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "lavapipe-rtquery-demo", .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance inst; CHECK(vkCreateInstance(&ici, NULL, &inst));

    uint32_t pd_count = 0; CHECK(vkEnumeratePhysicalDevices(inst, &pd_count, NULL));
    if (!pd_count) { fprintf(stderr, "no physical devices\n"); return 1; }
    VkPhysicalDevice pd; CHECK(vkEnumeratePhysicalDevices(inst, &pd_count, &pd));
    g_pd = pd;
    VkPhysicalDeviceProperties props; vkGetPhysicalDeviceProperties(pd, &props);
    printf("Device: %s | API %u.%u.%u\n", props.deviceName,
           VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion), VK_VERSION_PATCH(props.apiVersion));

    /* verify the RT extensions are advertised before enabling them */
    uint32_t ext_count = 0;
    CHECK(vkEnumerateDeviceExtensionProperties(pd, NULL, &ext_count, NULL));
    VkExtensionProperties *exts = malloc(ext_count * sizeof(*exts));
    CHECK(vkEnumerateDeviceExtensionProperties(pd, NULL, &ext_count, exts));
    const char *dev_exts[] = { VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
                               VK_KHR_RAY_QUERY_EXTENSION_NAME,
                               VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
                               VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME };
    for (unsigned i = 0; i < 4; i++) {
        int found = 0;
        for (uint32_t j = 0; j < ext_count; j++) if (!strcmp(exts[j].extensionName, dev_exts[i])) found = 1;
        printf("EXT %-40s %s\n", dev_exts[i], found ? "YES" : "MISSING");
        if (!found) return 1;
    }

    uint32_t qf_count = 0; vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_count, NULL);
    VkQueueFamilyProperties *qfs = malloc(qf_count * sizeof(*qfs));
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_count, qfs);
    uint32_t qf = UINT32_MAX;
    for (uint32_t i = 0; i < qf_count; i++)
        if (qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { qf = i; break; }
    if (qf == UINT32_MAX) { fprintf(stderr, "no graphics queue\n"); return 1; }

    VkPhysicalDeviceBufferDeviceAddressFeatures bdaf = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES, .bufferDeviceAddress = VK_TRUE };
    VkPhysicalDeviceAccelerationStructureFeaturesKHR asf = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR,
        .pNext = &bdaf, .accelerationStructure = VK_TRUE };
    VkPhysicalDeviceRayQueryFeaturesKHR rqf = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR,
        .pNext = &asf, .rayQuery = VK_TRUE };
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = qf, .queueCount = 1, .pQueuePriorities = &prio };
    VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = &rqf, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci,
        .enabledExtensionCount = 4, .ppEnabledExtensionNames = dev_exts };
    VkDevice dev; CHECK(vkCreateDevice(pd, &dci, NULL, &dev));
    g_dev = dev;
    VkQueue queue; vkGetDeviceQueue(dev, qf, 0, &queue);

    pCreateAS = (PFN_vkCreateAccelerationStructureKHR)vkGetDeviceProcAddr(dev, "vkCreateAccelerationStructureKHR");
    pGetASBuildSizes = (PFN_vkGetAccelerationStructureBuildSizesKHR)vkGetDeviceProcAddr(dev, "vkGetAccelerationStructureBuildSizesKHR");
    pCmdBuildAS = (PFN_vkCmdBuildAccelerationStructuresKHR)vkGetDeviceProcAddr(dev, "vkCmdBuildAccelerationStructuresKHR");
    pGetASAddr = (PFN_vkGetAccelerationStructureDeviceAddressKHR)vkGetDeviceProcAddr(dev, "vkGetAccelerationStructureDeviceAddressKHR");
    if (!pCreateAS || !pGetASBuildSizes || !pCmdBuildAS || !pGetASAddr) {
        fprintf(stderr, "missing AS entry points\n"); return 1; }

    /* ---- build the two BLAS (builds recorded later, one command buffer) ---- */
    AS blas[2];
    blas[0] = build_blas_triangles(tri_verts, 1);
    blas[1] = build_blas_triangles(quad_verts, 2);
    printf("BLAS addrs: %llx %llx\n", (unsigned long long)blas[0].addr, (unsigned long long)blas[1].addr);

    /* ---- TLAS instances ---- */
    VkAccelerationStructureInstanceKHR instances[4];
    for (int i = 0; i < 4; i++) {
        instances[i] = (VkAccelerationStructureInstanceKHR){
            .transform = inst_xform[i], .instanceCustomIndex = (uint32_t)i, .mask = 0xFF,
            .instanceShaderBindingTableRecordOffset = 0,
            .flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR,
            .accelerationStructureReference = blas[inst_blas[i]].addr };
    }
    Buf ibuf = make_buffer(sizeof(instances),
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(vkMapMemory(dev, ibuf.mem, 0, sizeof(instances), 0, &ibuf.mapped));
    memcpy(ibuf.mapped, instances, sizeof(instances)); vkUnmapMemory(dev, ibuf.mem);

    VkAccelerationStructureGeometryInstancesDataKHR idata = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR,
        .arrayOfPointers = VK_FALSE, .data = { .deviceAddress = ibuf.addr } };
    VkAccelerationStructureGeometryKHR tgeom = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
        .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR, .geometry = { .instances = idata } };
    VkAccelerationStructureBuildGeometryInfoKHR tinfo = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
        .type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
        .flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR,
        .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
        .geometryCount = 1, .pGeometries = &tgeom };
    uint32_t tcount = 4;
    VkAccelerationStructureBuildSizesInfoKHR tsizes = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
    pGetASBuildSizes(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &tinfo, &tcount, &tsizes);
    Buf tstorage = make_buffer(tsizes.accelerationStructureSize,
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkAccelerationStructureCreateInfoKHR tasci = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
        .buffer = tstorage.buf, .offset = 0, .size = tsizes.accelerationStructureSize,
        .type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR };
    VkAccelerationStructureKHR tlas; CHECK(pCreateAS(dev, &tasci, NULL, &tlas));
    Buf tscratch = make_buffer(tsizes.buildScratchSize,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    tinfo.dstAccelerationStructure = tlas;
    tinfo.scratchData.deviceAddress = tscratch.addr;
    VkAccelerationStructureBuildRangeInfoKHR trange = {
        .primitiveCount = 4, .primitiveOffset = 0, .firstVertex = 0, .transformOffset = 0 };

    /* ---- vertex SSBO for the fragment shader's normal reconstruction ---- */
    float ssbo_verts[27];
    memcpy(ssbo_verts, tri_verts, sizeof(tri_verts));
    memcpy(ssbo_verts + 9, quad_verts, sizeof(quad_verts));
    Buf vssbo = make_buffer(sizeof(ssbo_verts), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(vkMapMemory(dev, vssbo.mem, 0, sizeof(ssbo_verts), 0, &vssbo.mapped));
    memcpy(vssbo.mapped, ssbo_verts, sizeof(ssbo_verts)); vkUnmapMemory(dev, vssbo.mem);

    /* ---- color image + readback buffer (as in triangle.c) ---- */
    const VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;
    VkImageCreateInfo imci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D, .format = fmt,
        .extent = { W, H, 1 }, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    VkImage img; CHECK(vkCreateImage(dev, &imci, NULL, &img));
    VkMemoryRequirements imreq; vkGetImageMemoryRequirements(dev, img, &imreq);
    VkMemoryAllocateInfo imai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = imreq.size,
        .memoryTypeIndex = find_mem(pd, imreq, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    VkDeviceMemory img_mem; CHECK(vkAllocateMemory(dev, &imai, NULL, &img_mem));
    CHECK(vkBindImageMemory(dev, img, img_mem, 0));
    VkImageViewCreateInfo ivci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkImageView view; CHECK(vkCreateImageView(dev, &ivci, NULL, &view));

    VkDeviceSize buf_size = (VkDeviceSize)W * H * 4;
    Buf rbuf = make_buffer(buf_size, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

    /* ---- render pass / framebuffer ---- */
    VkAttachmentDescription att = { .format = fmt, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL };
    VkAttachmentReference aref = { .attachment = 0, .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1, .pColorAttachments = &aref };
    VkRenderPassCreateInfo rpci = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &att, .subpassCount = 1, .pSubpasses = &sub };
    VkRenderPass rp; CHECK(vkCreateRenderPass(dev, &rpci, NULL, &rp));
    VkFramebufferCreateInfo fbci = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = rp, .attachmentCount = 1, .pAttachments = &view, .width = W, .height = H, .layers = 1 };
    VkFramebuffer fb; CHECK(vkCreateFramebuffer(dev, &fbci, NULL, &fb));

    /* ---- descriptors: binding 0 = TLAS, binding 1 = vertex SSBO ---- */
    VkDescriptorSetLayoutBinding binds[2] = {
        { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
          .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT },
        { .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT } };
    VkDescriptorSetLayoutCreateInfo dslci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2, .pBindings = binds };
    VkDescriptorSetLayout dsl; CHECK(vkCreateDescriptorSetLayout(dev, &dslci, NULL, &dsl));
    VkDescriptorPoolSize poolsz[2] = {
        { .type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, .descriptorCount = 1 },
        { .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1 } };
    VkDescriptorPoolCreateInfo dpci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .poolSizeCount = 2, .pPoolSizes = poolsz, .maxSets = 1 };
    VkDescriptorPool dpool; CHECK(vkCreateDescriptorPool(dev, &dpci, NULL, &dpool));
    VkDescriptorSetAllocateInfo dsai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = dpool, .descriptorSetCount = 1, .pSetLayouts = &dsl };
    VkDescriptorSet dset; CHECK(vkAllocateDescriptorSets(dev, &dsai, &dset));
    VkWriteDescriptorSetAccelerationStructureKHR was = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
        .accelerationStructureCount = 1, .pAccelerationStructures = &tlas };
    VkDescriptorBufferInfo dbi = { .buffer = vssbo.buf, .offset = 0, .range = VK_WHOLE_SIZE };
    VkWriteDescriptorSet writes[2] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .pNext = &was,
          .dstSet = dset, .dstBinding = 0, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
          .dstSet = dset, .dstBinding = 1, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi } };
    vkUpdateDescriptorSets(dev, 2, writes, 0, NULL);

    /* ---- pipeline: fullscreen VS + ray-query FS, push-constant camera ---- */
    size_t vsz, fsz;
    char *vcode = read_file("rtquery_vert.spv", &vsz);
    char *fcode = read_file("rtquery_frag.spv", &fsz);
    VkShaderModuleCreateInfo smci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = vsz, .pCode = (uint32_t *)vcode };
    VkShaderModule vmod; CHECK(vkCreateShaderModule(dev, &smci, NULL, &vmod));
    smci.codeSize = fsz; smci.pCode = (uint32_t *)fcode;
    VkShaderModule fmod; CHECK(vkCreateShaderModule(dev, &smci, NULL, &fmod));
    VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vmod, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fmod, .pName = "main" } };
    VkPipelineVertexInputStateCreateInfo vin = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkViewport vp = { 0, 0, (float)W, (float)H, 0.0f, 1.0f };
    VkRect2D sc = { { 0, 0 }, { W, H } };
    VkPipelineViewportStateCreateInfo vps = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .pViewports = &vp, .scissorCount = 1, .pScissors = &sc };
    VkPipelineRasterizationStateCreateInfo ras = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState blend_att = { .colorWriteMask =
        VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT };
    VkPipelineColorBlendStateCreateInfo blend = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &blend_att };
    VkPushConstantRange pcr = { .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT, .offset = 0, .size = 64 };
    VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr };
    VkPipelineLayout pl; CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &pl));
    VkGraphicsPipelineCreateInfo gpci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2, .pStages = stages, .pVertexInputState = &vin, .pInputAssemblyState = &ia,
        .pViewportState = &vps, .pRasterizationState = &ras, .pMultisampleState = &ms,
        .pColorBlendState = &blend, .layout = pl, .renderPass = rp, .subpass = 0 };
    VkPipeline pipe; CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, NULL, &pipe));

    /* camera: origin (0, 1.35, 4.6) looking at (0, -0.15, -0.6), fovY 40deg */
    float origin[3] = { 0.0f, 1.35f, 4.6f }, target[3] = { 0.0f, -0.15f, -0.6f };
    float fwd[3], right[3], upv[3], d[3];
    for (int i = 0; i < 3; i++) d[i] = target[i] - origin[i];
    float dl = sqrtf(d[0]*d[0] + d[1]*d[1] + d[2]*d[2]);
    for (int i = 0; i < 3; i++) fwd[i] = d[i] / dl;
    /* right = normalize(cross(fwd, worldUp)) */
    float cx = fwd[1] * 0.0f - fwd[2] * 1.0f, cy = fwd[2] * 0.0f - fwd[0] * 0.0f, cz = fwd[0] * 1.0f - fwd[1] * 0.0f;
    float cl = sqrtf(cx*cx + cy*cy + cz*cz);
    right[0] = cx / cl; right[1] = cy / cl; right[2] = cz / cl;
    /* upv = cross(right, fwd) */
    upv[0] = right[1] * fwd[2] - right[2] * fwd[1];
    upv[1] = right[2] * fwd[0] - right[0] * fwd[2];
    upv[2] = right[0] * fwd[1] - right[1] * fwd[0];
    float push[16] = {
        origin[0], origin[1], origin[2], tanf(20.0f * 3.14159265f / 180.0f),
        fwd[0], fwd[1], fwd[2], (float)W / (float)H,
        right[0], right[1], right[2], 0.0f,
        upv[0], upv[1], upv[2], 0.0f };

    /* ---- command buffer: build AS, then render, then copy out ---- */
    VkCommandPoolCreateInfo cpci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qf };
    VkCommandPool pool; CHECK(vkCreateCommandPool(dev, &cpci, NULL, &pool));
    VkCommandBufferAllocateInfo cbai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cb; CHECK(vkAllocateCommandBuffers(dev, &cbai, &cb));
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK(vkBeginCommandBuffer(cb, &cbbi));

    const VkAccelerationStructureBuildRangeInfoKHR *blas_ranges[2] = { &g_blas_range[0], &g_blas_range[1] };
    pCmdBuildAS(cb, 2, g_blas_info, blas_ranges);
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
        .dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &mb, 0, NULL, 0, NULL);
    const VkAccelerationStructureBuildRangeInfoKHR *tlas_ranges[1] = { &trange };
    pCmdBuildAS(cb, 1, &tinfo, tlas_ranges);
    mb.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);

    VkClearValue clear = { .color = { .float32 = { 0.02f, 0.02f, 0.04f, 1.0f } } };
    VkRenderPassBeginInfo rpbi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = rp, .framebuffer = fb, .renderArea = { { 0, 0 }, { W, H } },
        .clearValueCount = 1, .pClearValues = &clear };
    vkCmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &dset, 0, NULL);
    vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 64, push);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRenderPass(cb);
    VkBufferImageCopy region = { .bufferOffset = 0, .bufferRowLength = 0, .bufferImageHeight = 0,
        .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .imageOffset = { 0, 0, 0 }, .imageExtent = { W, H, 1 } };
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rbuf.buf, 1, &region);
    CHECK(vkEndCommandBuffer(cb));
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
    CHECK(vkQueueWaitIdle(queue));

    /* ---- read back, report stats, save PNG ---- */
    CHECK(vkMapMemory(dev, rbuf.mem, 0, buf_size, 0, &rbuf.mapped));
    const uint8_t *px = (const uint8_t *)rbuf.mapped;
    /* distinct-color count via open-addressing hash set */
    static uint32_t seen[1 << 20];
    uint32_t distinct = 0;
    for (int i = 0; i < W * H; i++) {
        uint32_t v; memcpy(&v, px + (size_t)i * 4, 4);
        uint32_t h = (v * 2654435761u) >> 12;
        while (seen[h] && seen[h] != v) h = (h + 1) & ((1 << 20) - 1);
        if (!seen[h]) { seen[h] = v; distinct++; }
    }
    printf("distinct colors: %u\n", distinct);
    const int samples[][2] = { {400,300}, {400,520}, {400,80}, {60,60}, {650,430}, {200,200} };
    for (unsigned i = 0; i < sizeof(samples)/sizeof(samples[0]); i++) {
        const uint8_t *p = px + ((size_t)samples[i][1] * W + samples[i][0]) * 4;
        printf("px(%d,%d) = %02x %02x %02x %02x\n", samples[i][0], samples[i][1], p[0], p[1], p[2], p[3]);
    }
    if (!stbi_write_png(out_png, W, H, 4, rbuf.mapped, W * 4)) {
        fprintf(stderr, "PNG write failed\n"); return 1; }
    printf("Wrote %s (%dx%d)\n", out_png, W, H);
    vkUnmapMemory(dev, rbuf.mem);
    return 0;
}
