import hashlib
import sys
import urllib.request
import zipfile
from pathlib import Path

root = Path(sys.argv[1])
archives = {
    "volepsi-visa.zip": (
        "723278e1f60f307f0e51d30c97b2fc8f30b7296ce85a67133eb7326899b6cbc3", root / "source"
    ),
    "sparsehash-c11.zip": (
        "d29a58d4cd4ad434593585828a553cb5fefe71bf9fa7e4afffba5c25ce428a5d", root / "sparsehash"
    ),
}
for name, (expected, dest) in archives.items():
    src = root / name
    with urllib.request.urlopen(
        "https://raw.githubusercontent.com/mpc-anon/PUPSI/main/native/vendor/" + name, timeout=90
    ) as response, src.open("wb") as file:
        file.write(response.read())
    if hashlib.sha256(src.read_bytes()).hexdigest() != expected:
        raise RuntimeError("Upstream SHA-256 mismatch for " + name)
    dest.mkdir()
    with zipfile.ZipFile(src) as z:
        for entry in z.infolist():
            relative = Path(*Path(entry.filename).parts[1:])
            target = dest / relative
            if not target.resolve().is_relative_to(dest.resolve()):
                raise ValueError("archive escapes destination")
            if entry.is_dir():
                target.mkdir(parents=True, exist_ok=True)
            else:
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(z.read(entry))

# API adapter for the libOTe revision in the pinned PUPSI build container.
source = root / "source"
patches = {
    "volePSI/RsOprf.h": [
        (".mMultType =", ".mLpnMultType ="),
    ],
    "volePSI/RsOprf.cpp": [
        (".mMalType =", ".mSecurityType ="),
        (
            "mVoleSender.configure(mPaxos.size(), oc::SilentBaseType::Base);",
            "mVoleSender.configure(mPaxos.size(), mVoleSender.mSecurityType, "
            "mVoleSender.mLpnMultType, oc::SilentBaseType::Base);",
        ),
        (
            "mVoleRecver.configure(n, oc::SilentBaseType::Base);",
            "mVoleRecver.configure(n, mVoleRecver.mSecurityType, "
            "mVoleRecver.mLpnMultType, oc::SilentBaseType::Base);",
        ),
    ],
}
# GMW uses regular-noise Silent OT, so only the base-OT count is needed.
patches["volePSI/GMW/SilentTripleGen.cpp"] = [
    (".silentBaseOtCount()", ".baseCount().mBaseOtCount"),
]
for name, substitutions in patches.items():
    path = source / name
    text = path.read_text()
    for old, new in substitutions:
        if old not in text:
            raise RuntimeError("Expected libOTe API spelling absent in " + name)
        text = text.replace(old, new)
    path.write_text(text)
gmw = source / "volePSI/GMW/SilentTripleGen.cpp"
text = gmw.read_text()
first = text.index("\n\t\tfor (u64 i = 0; i < mSenderOT.size(); i++)", text.index("void SilentTripleGen::setBaseOts"))
last = text.index("\n\t\tmHasBase = true;", first)
old = text[first:last]
if old.count(".setSilentBaseOts(") != 2:
    raise RuntimeError("Unexpected upstream GMW base OT implementation")
replacement = """
        for (auto& ot : mSenderOT)
        {
            const auto count = ot.baseCount();
            if (count.mBaseVoleCount != 0)
                throw std::runtime_error("GMW expects regular-noise Silent OT");
            ot.setBaseCors(sendOts.subspan(0, count.mBaseOtCount), {}, mPrng.get<block>());
            sendOts = sendOts.subspan(count.mBaseOtCount);
        }
        u64 choiceOffset = 0;
        for (auto& ot : mRecverOT)
        {
            const auto count = ot.baseCount();
            if (count.mBaseVoleCount != 0)
                throw std::runtime_error("GMW expects regular-noise Silent OT");
            oc::BitVector choices(count.mBaseOtCount);
            for (u64 j = 0; j < count.mBaseOtCount; ++j)
                choices[j] = static_cast<bool>(mBase.mRecvChoiceBits[choiceOffset + j]);
            ot.setBaseCors(recvOts.subspan(0, count.mBaseOtCount), choices, {}, {});
            recvOts = recvOts.subspan(count.mBaseOtCount);
            choiceOffset += count.mBaseOtCount;
        }
"""
gmw.write_text(text[:first] + replacement + text[last:])
with (source / "CMakeLists.txt").open("a") as file:
    file.write(
        "\nadd_executable(align-native /app/native/align_bench.cpp)\n"
        "target_link_libraries(align-native PRIVATE volePSI)\n"
    )
