// 去 Magisk 纯净 boot_noroot.img 打包脚本：
// 彻底移除 magiskinit / .backup/.magisk / overlay.d / magisk.xz / u:r:magisk:s0，
// 改用静态 elish618_bootinit + 独立 elish618_resetprop + 原厂已内置的 u:r:init:s0 域，
// 使产物既可独立免 Root 启动，又能直接交由官方 KernelSU Manager (ksud) 原生修补。
import assert from "node:assert/strict";
import {existsSync, mkdirSync, readFileSync, writeFileSync} from "node:fs";
import {basename, dirname, join} from "node:path";
import {gunzipSync, gzipSync} from "node:zlib";
import {
    components, extraFiles, kernelDir, readComponent, softwareFace,
    updateInit, updateVendorManifest, useMiTee,
} from "./packaging/ramdisk.mjs";

const [baseBootPath, kernelImagePath, outBootPath] = process.argv.slice(2);
assert(
    baseBootPath && kernelImagePath && outBootPath,
    "用法: node scripts/pack-pure-boot.mjs <base boot_noroot.img> <kernel Image> <out pure boot_noroot.img>"
);

const align = (size, unit) => Math.ceil(size / unit) * unit;
const pad = (data, unit) => Buffer.concat([data], align(data.length, unit));

function appendCpioEntry(records, templateHeader, filePath, inode, data, mode) {
    const header = Buffer.from(templateHeader);
    const name = Buffer.from(filePath + "\0");
    header.write(inode.toString(16).padStart(8, "0"), 6, 8, "ascii");
    header.write(mode.toString(16).padStart(8, "0"), 14, 8, "ascii");
    header.write((0).toString(16).padStart(8, "0"), 22, 8, "ascii"); // uid=0
    header.write((0).toString(16).padStart(8, "0"), 30, 8, "ascii"); // gid=0
    header.write((mode & 0o170000) === 0o040000 ? "00000002" : "00000001", 38, 8, "ascii"); // nlink
    header.write(data.length.toString(16).padStart(8, "0"), 54, 8, "ascii");
    header.write(name.length.toString(16).padStart(8, "0"), 94, 8, "ascii");
    records.push(pad(Buffer.concat([header, name]), 4), pad(data, 4));
}

const bootInitBin = readFileSync("build/graphics/elish618_bootinit");
const resetpropBin = readFileSync("build/graphics/elish618_resetprop");
const bootImage = readFileSync(kernelImagePath);
const kernelRelMatch = bootImage.toString("latin1").match(/Linux version (\S+) /);
assert(kernelRelMatch, "无法从内核 Image 提取 Linux version 字符串");
const bootCmdline = process.env.ELISH_BOOT_CMDLINE || null;

const old = readFileSync(baseBootPath);
const header = Buffer.from(old.subarray(0, 4096));
assert.equal(header.toString("ascii", 0, 8), "ANDROID!");
assert.equal(header.readUInt32LE(40), 3);
if (bootCmdline) {
    assert(Buffer.byteLength(bootCmdline, "ascii") < 1536, "boot cmdline 超过 Boot Header v3 上限");
    header.fill(0, 44, 44 + 1536);
    header.write(bootCmdline, 44, "ascii");
}

const ramdiskStart = 4096 + align(header.readUInt32LE(8), 4096);
const cpio = gunzipSync(old.subarray(ramdiskStart, ramdiskStart + header.readUInt32LE(12)));

const pending = new Map(components);
const bootExtra = [...extraFiles];
const touchFirmware = new Map([["nt36523-csot.bin", "fw01"], ["nt36523-boe.bin", "fw02_pen"]]);

// GKI 内核将 v4l2-mem2mem / videobuf2-dma-contig 直接内建进 vmlinux，不再打包独立 .ko
const optionalBuiltinKos = new Set(["v4l2-mem2mem.ko", "videobuf2-dma-contig.ko"]);
for (const modName of optionalBuiltinKos) {
    if (pending.has(modName) && !existsSync(pending.get(modName))) {
        pending.delete(modName);
    }
}

// 允许额外通过 ELISH_EXTRA_KO_DIR 或 kernelDir 注入 Spectra 480 ICP/BPS/IPE 模块（如存在）
for (const optMod of ["qcom-camss-icp.ko", "qcom-camss-bps.ko", "qcom-camss-ipe.ko"]) {
    const p = join(kernelDir, optMod);
    if (existsSync(p) && !pending.has(optMod)) {
        pending.set(optMod, p);
        bootExtra.push(optMod);
    }
}

const chargerFiles = new Map([
    ["lib", null],
    ["lib/modules", null],
    ["lib/modules/modules.dep", Buffer.from("elish_dual_fg.ko:\n")],
    ["lib/modules/modules.load.charger", Buffer.from("elish_dual_fg.ko\n")],
    ["lib/modules/elish_dual_fg.ko", readComponent("elish_dual_fg.ko")],
]);

const droppedStageFiles = new Set([
    "magisk.xz",
    "init-ld.xz",
    "adbd_elish",
    "elish618_noroot.sh",
    "elish618_ksu.sh",
]);

const execStageNames = new Set([
    "elish618_thermal",
    "elish618_power",
    "elish618_memtrack",
    "elish618_wait_wifi",
    "elish618_wifi",
    "elish618_codec2",
    "elish618_bootctrl",
    "elish618_office_index.sh",
    "elish618_fingerprint.sh",
    "elish618_facesvc.sh",
    "elish618_otg.sh",
    "elish618_common.sh",
    "elish618_mediadrm.sh",
    "resetprop",
]);

const records = [];
const stageEntries = new Map(); // filename -> {data, mode}
let templateHeader = null;
let hasManifest = false;
let hasTurnip = false;
let hasPostinstall = false;
let hasStockFirstStageInit = false;
let nextInode = 1;
let offset = 0;

for (;;) {
    assert.equal(cpio.toString("ascii", offset, offset + 6), "070701");
    const inode = parseInt(cpio.toString("ascii", offset + 6, offset + 14), 16);
    const mode = parseInt(cpio.toString("ascii", offset + 14, offset + 22), 16);
    nextInode = Math.max(nextInode, inode + 1);
    const size = parseInt(cpio.toString("ascii", offset + 54, offset + 62), 16);
    const len = parseInt(cpio.toString("ascii", offset + 94, offset + 102), 16);
    const file = cpio.toString("utf8", offset + 110, offset + 109 + len);
    const body = align(offset + 110 + len, 4);
    const next = align(body + size, 4);

    if (file === "overlay.d/sbin/ashmem_linux.ko") {
        templateHeader = Buffer.from(cpio.subarray(offset, offset + 110));
    }
    if (file === "postinstall") hasPostinstall = true;
    if (file === "system/bin/init") hasStockFirstStageInit = true;

    if (file === "TRAILER!!!") {
        assert(templateHeader, "底包缺少模板 cpio 头 (overlay.d/sbin/ashmem_linux.ko)");
        assert(hasStockFirstStageInit, "底包缺少原厂 system/bin/init");
        if (!hasPostinstall) {
            appendCpioEntry(records, templateHeader, "postinstall", nextInode++, Buffer.alloc(0), 0o040755);
        }

        // 1) 安装去 Magisk 静态 /init (elish618_bootinit)
        appendCpioEntry(records, templateHeader, "init", nextInode++, bootInitBin, 0o100755);

        // 2) 关机充电第一阶段模块
        for (const [p, data] of chargerFiles) {
            appendCpioEntry(records, templateHeader, p, nextInode++, data ?? Buffer.alloc(0),
                data ? 0o100644 : 0o040755);
        }

        // 3) 补齐未在旧底包出现的新增 stage 组件与独立 resetprop / init.usb.configfs.rc
        stageEntries.set("resetprop", {data: resetpropBin, mode: 0o100755});
        stageEntries.set("init.usb.configfs.rc", {
            data: readFileSync("scripts/ramdisk/init.usb.configfs.rc"),
            mode: 0o100644,
        });
        for (const name of bootExtra) {
            if (!pending.has(name)) continue;
            const m = execStageNames.has(name) || name.endsWith(".sh") ? 0o100755 : 0o100644;
            const data = components.has(name) ? readComponent(name) : readFileSync(pending.get(name));
            stageEntries.set(name, {data, mode: m});
            pending.delete(name);
        }

        // 4) 将全部运行期组件写入 /elish_stage（不使用 overlay.d 与 .backup）
        appendCpioEntry(records, templateHeader, "elish_stage", nextInode++, Buffer.alloc(0), 0o040755);
        for (const [name, {data, mode: m}] of stageEntries) {
            appendCpioEntry(records, templateHeader, "elish_stage/" + name, nextInode++, data, m);
        }

        records.push(cpio.subarray(offset, next));
        offset = next;
        break;
    }

    // 彻底剥离所有 Magisk 痕迹、旧 init 交接文件、旧充电模块路径
    if (
        file === ".backup" || file.startsWith(".backup/") ||
        file === "init" || file === "init.real" || file === "init.magisk" || file === "kernelsu.ko" ||
        file === "overlay.d" || file.startsWith("overlay.d/system") ||
        chargerFiles.has(file)
    ) {
        offset = next;
        continue;
    }

    // 把旧 overlay.d/init.elish618.rc 与 overlay.d/sbin/* 迁移至干净的 /elish_stage/
    if (file === "overlay.d/init.elish618.rc") {
        // 不附加 Magisk noroot/ksu 清理尾段，并把全部 u:r:magisk:s0 替换为原厂策略内置的 u:r:init:s0
        let rcText = updateInit(cpio.toString("utf8", body, body + size), {ksu: false}).toString("utf8");
        const norootIdx = rcText.indexOf("\n# 无 Root 版");
        if (norootIdx >= 0) rcText = rcText.slice(0, norootIdx) + "\n";
        rcText = rcText.replaceAll("u:r:magisk:s0", "u:r:init:s0");
        // Android 17 second_stage 会在解析 init.rc 前主动卸载 /debug_ramdisk；
        // 在 early-init 首位把 /dev/.elish_stage 绑定回 /debug_ramdisk，保证所有既有路径无缝可用。
        rcText =
            "# 恢复 /debug_ramdisk 绑定（绕过 Android 17 second_stage 卸载 /debug_ramdisk）\n" +
            "on early-init\n" +
            "    mount none /dev/.elish_stage /debug_ramdisk bind\n\n" +
            rcText;
        assert(!rcText.includes("u:r:magisk:s0"), "init.elish618.rc 残留 u:r:magisk:s0");
        assert(!rcText.includes("elish618_noroot.sh") && !rcText.includes("elish618_ksu.sh"),
            "init.elish618.rc 残留 Magisk 清理脚本引用");
        stageEntries.set("init.elish618.rc", {data: Buffer.from(rcText, "utf8"), mode: 0o100644});
        offset = next;
        continue;
    }

    if (file === "overlay.d/sbin") {
        offset = next;
        continue;
    }

    if (file.startsWith("overlay.d/sbin/")) {
        const key = basename(file);
        assert(!key.startsWith("miface__"), "请使用未启用人脸试验的 FPC 底包");
        if (droppedStageFiles.has(key) || (optionalBuiltinKos.has(key) && !pending.has(key)) || (useMiTee && softwareFace.has(key))) {
            offset = next;
            continue;
        }
        if (touchFirmware.has(key)) {
            const original = `firmware/novatek/novatek_nt36523_k81a_${touchFirmware.get(key)}.bin`;
            assert(size && cpio.subarray(body, body + size).equals(readFileSync(original)),
                `触控固件不匹配: ${key}`);
            touchFirmware.delete(key);
        }
        if (key === "vendor_manifest_618.xml") {
            hasManifest = true;
            stageEntries.set(key, {
                data: updateVendorManifest(cpio.toString("utf8", body, body + size)),
                mode: 0o100644,
            });
        } else if (key === "vulkan.adreno.so") {
            assert(!hasTurnip, "重复的 Turnip 驱动");
            hasTurnip = true;
            stageEntries.set(key, {data: readComponent("vulkan.adreno.so"), mode: 0o100644});
            pending.delete("vulkan.adreno.so");
        } else if (pending.has(key)) {
            stageEntries.set(key, {data: readComponent(key), mode});
            pending.delete(key);
        } else {
            stageEntries.set(key, {data: Buffer.from(cpio.subarray(body, body + size)), mode});
        }
        offset = next;
        continue;
    }

    // 其他原厂 ramdisk 条目（system/bin/init、first_stage_ramdisk、recovery 等）原样保留
    records.push(cpio.subarray(offset, next));
    offset = next;
}

assert(hasManifest, "缺少 vendor HAL 主清单");
assert(hasTurnip, "缺少 Turnip 驱动");
assert.equal(pending.size, 0, "未消费的组件: " + [...pending.keys()].join(", "));
assert.equal(touchFirmware.size, 0, "缺少面板触控固件: " + [...touchFirmware.keys()].join(", "));
assert(cpio.subarray(offset).every(b => !b));

const ramdisk = gzipSync(pad(Buffer.concat(records), 512), {level: 6});
header.writeUInt32LE(bootImage.length, 8);
header.writeUInt32LE(ramdisk.length, 12);
const boot = Buffer.concat([header, pad(bootImage, 4096), pad(ramdisk, 4096)]);

mkdirSync(dirname(outBootPath), {recursive: true});
writeFileSync(outBootPath, boot);
console.log(
    `[pure-boot] ${outBootPath} | kernel=${kernelRelMatch[1]} (${bootImage.length} B) | ` +
    `ramdisk=${ramdisk.length} B | stage_files=${stageEntries.size} | total=${boot.length} B`
);
