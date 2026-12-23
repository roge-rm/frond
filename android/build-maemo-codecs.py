#!/usr/bin/env python3
"""Build the Nokia 770 audio codecs with the NDK, or libilbc and optionally the decoders for a native build."""

import argparse
import hashlib
from pathlib import Path
import platform
import shutil
import subprocess
import tarfile
import urllib.request


FFMPEG = ('ffmpeg-7.1.6', 'https://ffmpeg.org/releases/ffmpeg-7.1.6.tar.xz',
          'd1406dea139dba8b99409d78222272fe25fe30cc5dad7e11c70874f45e4ed17f')
ILBC = ('libilbc-3.0.4',
        'https://github.com/TimothyGu/libilbc/releases/download/v3.0.4/libilbc-3.0.4.tar.gz',
        '6820081a5fc58f86c119890f62cac53f957adb40d580761947a0871cea5e728f')
FAAD = ('faad2-2.11.4', 'https://codeload.github.com/knik0/faad2/tar.gz/refs/tags/2.11.4',
        'ee479ccbae4a8387ab696e6f21a481bd83fe3881471cafa81b4ae59d7d3aed43')
TARGETS = {
    'arm64-v8a': ('aarch64-linux-android', 'aarch64'),
    'x86_64': ('x86_64-linux-android', 'x86_64'),
}
# The FFmpeg in every package: only the decoders Frond uses, none of its GPL or nonfree parts.
FFMPEG_OPTIONS = (
    '--enable-pic', '--enable-static', '--enable-version3', '--disable-shared',
    '--disable-autodetect', '--disable-x86asm', '--disable-everything',
    '--disable-programs', '--disable-doc', '--disable-network', '--disable-avdevice',
    '--disable-avfilter', '--disable-avformat', '--disable-swresample', '--disable-swscale',
    '--enable-decoder=aac,amrnb,amrwb,ilbc',
)
OUTPUTS = (
    'include/libavcodec/avcodec.h', 'include/libavutil/samplefmt.h', 'include/ilbc.h',
    'include/ilbc_export.h', 'include/neaacdec.h', 'lib/libavcodec.a', 'lib/libavutil.a',
    'lib/libilbc.a', 'lib/libfaad.a',
)


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def fetch(root, name, url, expected, cache=None):
    source = root / name
    stamp = source / '.frond-sha256'
    if stamp.is_file() and stamp.read_text().strip() == expected:
        return source

    archive = root / (name + ('.tar.xz' if url.endswith('.tar.xz') else '.tar.gz'))
    cached = cache / archive.name if cache else None
    if cached and cached.is_file() and digest(cached) == expected:
        archive = cached
    if not archive.is_file() or digest(archive) != expected:
        partial = archive.with_suffix('.part')
        try:
            urllib.request.urlretrieve(url, partial)
            if digest(partial) != expected:
                raise RuntimeError(f'SHA-256 mismatch: {url}')
            partial.replace(archive)
        finally:
            partial.unlink(missing_ok=True)
    if source.is_dir():
        shutil.rmtree(source)
    with tarfile.open(archive) as tar:
        # Debian 12's Python, in the AppImage image, has no filters.
        tar.extractall(root, **({'filter': 'data'} if hasattr(tarfile, 'data_filter') else {}))
    stamp.write_text(expected + '\n')
    return source


def run(*args, cwd=None):
    subprocess.run([str(arg) for arg in args], cwd=cwd, check=True)


def build_ffmpeg(source, build, install, *options):
    build.mkdir()
    run(source / 'configure', f'--prefix={install}', *options, *FFMPEG_OPTIONS, cwd=build)
    run('make', '-j4', 'install', cwd=build)


def android_ffmpeg_options(ndk, triple, arch):
    toolchain = ndk / 'toolchains/llvm/prebuilt/linux-x86_64'
    binary = toolchain / 'bin'
    return (
        f'--arch={arch}', '--target-os=android',
        '--enable-cross-compile', f'--sysroot={toolchain / "sysroot"}',
        f'--cc={binary / (triple + "26-clang")}',
        f'--cxx={binary / (triple + "26-clang++")}',
        f'--ar={binary / "llvm-ar"}', f'--nm={binary / "llvm-nm"}',
        f'--ranlib={binary / "llvm-ranlib"}', f'--strip={binary / "llvm-strip"}')


def build_cmake(source, build, target, *options):
    run('cmake', '-S', source, '-B', build, '-G', 'Ninja',
        '-DBUILD_SHARED_LIBS=OFF', '-DCMAKE_BUILD_TYPE=Release',
        '-DCMAKE_POSITION_INDEPENDENT_CODE=ON', *options)
    run('cmake', '--build', build, '--target', target, '--parallel', '4')


def build_ilbc(source, build, install, *options):
    build_cmake(source, build, 'ilbc', *options)
    (install / 'include').mkdir(parents=True, exist_ok=True)
    (install / 'lib').mkdir(exist_ok=True)
    shutil.copy(source / 'ilbc.h', install / 'include')
    shutil.copy(build / 'ilbc_export.h', install / 'include')
    shutil.copy(build / 'libilbc.a', install / 'lib')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--ndk', type=Path)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--abi', choices=TARGETS)
    mode.add_argument('--native', action='store_true')
    parser.add_argument('--decoders', action='store_true', help='with --native, build FFmpeg and FAAD2 too')
    parser.add_argument('--native-cc')
    parser.add_argument('--native-cxx')
    parser.add_argument('--root', type=Path, required=True)
    parser.add_argument('--source-cache', type=Path)
    args = parser.parse_args()
    if args.abi and not args.ndk:
        parser.error('--abi needs --ndk')
    if bool(args.native_cc) != bool(args.native_cxx) or (args.native_cc and not args.native):
        parser.error('set both cross compilers with --native')
    if args.decoders and not args.native:
        parser.error('--decoders needs --native')
    decoders = args.decoders or bool(args.abi)
    root = args.root.resolve()
    ndk = args.ndk.resolve() if args.ndk else None
    build = root / (args.abi or 'native')
    install = build / 'install'
    stamp = build / '.built'
    options, ffmpeg_options = [], []
    if args.native:
        toolchain = platform.machine().encode()
        if args.native_cc:
            target = subprocess.check_output([args.native_cc, '-dumpmachine'], text=True).strip()
            options = ['-DCMAKE_SYSTEM_NAME=Linux', f'-DCMAKE_SYSTEM_PROCESSOR={target.split("-")[0]}',
                       f'-DCMAKE_C_COMPILER={args.native_cc}', f'-DCMAKE_CXX_COMPILER={args.native_cxx}']
            ffmpeg_options = [f'--cc={args.native_cc}', f'--cxx={args.native_cxx}']
            if target != subprocess.check_output(['cc', '-dumpmachine'], text=True).strip():
                ffmpeg_options += ['--enable-cross-compile', '--target-os=linux', f'--arch={target.split("-")[0]}',
                                   f'--cross-prefix={target}-']
            toolchain += '\0'.join((target, args.native_cc, args.native_cxx)).encode()
        outputs = OUTPUTS if decoders else ('include/ilbc.h', 'include/ilbc_export.h', 'lib/libilbc.a')
        toolchain += b'\0decoders' if decoders else b''
    else:
        toolchain = str(ndk).encode() + (ndk / 'source.properties').read_bytes()
        options = [f'-DCMAKE_TOOLCHAIN_FILE={ndk / "build/cmake/android.toolchain.cmake"}',
                   f'-DANDROID_ABI={args.abi}', '-DANDROID_PLATFORM=android-26', '-DANDROID_STL=c++_shared']
        ffmpeg_options = android_ffmpeg_options(ndk, *TARGETS[args.abi])
        outputs = OUTPUTS
    identity = hashlib.sha256(Path(__file__).read_bytes() + toolchain).hexdigest()
    if (stamp.is_file() and stamp.read_text().strip() == identity
            and all((install / output).is_file() for output in outputs)):
        print(f'Maemo codecs {args.abi or "native"}: cached')
        return

    sources = root / 'sources'
    sources.mkdir(parents=True, exist_ok=True)
    ilbc = fetch(sources, *ILBC, cache=args.source_cache)
    if build.is_dir():
        shutil.rmtree(build)
    build.mkdir()
    if decoders:
        ffmpeg = fetch(sources, *FFMPEG, cache=args.source_cache)
        faad = fetch(sources, *FAAD, cache=args.source_cache)
        build_ffmpeg(ffmpeg, build / 'ffmpeg', install, *ffmpeg_options)
        faad_build = build / 'faad'
        build_cmake(faad, faad_build, 'faad', '-DFAAD_BUILD_CLI=OFF', *options)
        shutil.copy(faad_build / 'include/neaacdec.h', install / 'include')
        shutil.copy(faad_build / 'libfaad.a', install / 'lib')
    build_ilbc(ilbc, build / 'ilbc', install, *options)
    stamp.write_text(identity + '\n')


if __name__ == '__main__':
    main()
