#!/usr/bin/env python3
"""Builds the libcurl in the AppImages, which only does http and https. Runs inside the frond-appimage image.

It has what core/src/common/web/CurlFetcher.cpp uses and Debian's has: OpenSSL with the system's certificates, HTTP/2,
gzip, brotli and zstd, international host names and proxies, without the LDAP, RTMP, SSH and Kerberos libraries.
"""

import argparse
import hashlib
import importlib.util
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[2]
CURL = ('curl', '8.24.0', 'https://curl.se/download/curl-8.24.0.tar.xz',
        'fc2186817a3966cc99567da5d7284bcd5ed0538d654a634f666ebeeeebe4b174')
# versioned-symbols gives the symbols the names Debian's have.
OPTIONS = (
    '--enable-shared', '--disable-static', '--enable-versioned-symbols', '--enable-optimize', '--enable-threaded-resolver',
    '--with-openssl', '--with-ca-path=/etc/ssl/certs', '--with-ca-bundle=/etc/ssl/certs/ca-certificates.crt',
    '--with-nghttp2', '--with-zlib', '--with-brotli', '--with-zstd', '--with-libidn2', '--enable-ipv6', '--enable-proxy',
    '--enable-cookies', '--disable-ftp', '--disable-file', '--disable-ldap', '--disable-ldaps', '--disable-rtsp',
    '--disable-dict', '--disable-telnet', '--disable-tftp', '--disable-pop3', '--disable-imap', '--disable-smtp',
    '--disable-gopher', '--disable-mqtt', '--disable-ipfs', '--disable-websockets', '--disable-kerberos-auth',
    '--disable-negotiate-auth', '--disable-aws', '--disable-manual', '--disable-docs', '--without-libpsl',
    '--without-libgsasl', '--without-nghttp3', '--without-ngtcp2', '--without-quiche',
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', type=Path, required=True)
    parser.add_argument('--triple', required=True)
    parser.add_argument('--jobs', default='4')
    args = parser.parse_args()
    root = args.root.resolve()
    stamp, library = root / '.built', root / 'install/lib/libcurl.so.4'
    identity = hashlib.sha256(Path(__file__).read_bytes() + args.triple.encode()).hexdigest()
    if stamp.is_file() and stamp.read_text().strip() == identity and library.exists():
        print('curl: cached')
        return
    spec = importlib.util.spec_from_file_location('codecs', ROOT / 'android/build-maemo-codecs.py')
    codecs = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(codecs)
    sources = root / 'sources'
    sources.mkdir(parents=True, exist_ok=True)
    source = codecs.fetch(sources, f'{CURL[0]}-{CURL[1]}', *CURL[2:])
    build = root / 'build'
    for folder in (build, root / 'install'):
        if folder.is_dir():
            shutil.rmtree(folder)
    build.mkdir()
    subprocess.run([str(source / 'configure'), f'--prefix={root / "install"}', f'--host={args.triple}', *OPTIONS,
                    'LDFLAGS=-Wl,--build-id'], cwd=build, check=True)
    subprocess.run(['make', f'-j{args.jobs}', 'install'], cwd=build, check=True)
    stamp.write_text(identity + '\n')


if __name__ == '__main__':
    main()
