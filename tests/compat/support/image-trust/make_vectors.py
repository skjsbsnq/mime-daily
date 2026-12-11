"""Emit vectors.h for contract.c. All private test keys exist only in memory."""
import argparse
import hashlib
import struct
from datetime import datetime, timezone
from pathlib import Path

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding, rsa
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID, ObjectIdentifier


def tlv(tag, data):
    size = len(data)
    length = size.to_bytes(max(1, (size.bit_length() + 7) // 8), "big")
    if size >= 128:
        length = bytes([128 + len(length)]) + length
    return bytes([tag]) + length + data


def seq(*parts):
    return tlv(0x30, b"".join(parts))


def oid(hex_value):
    return tlv(6, bytes.fromhex(hex_value))


sha256 = seq(oid("608648016503040201"), tlv(5, b""))
rsa_id = seq(oid("2a864886f70d010101"), tlv(5, b""))
indirect = oid("2b060104018237020104")
signed_data = oid("2a864886f70d010702")
driver_eku = "1.3.6.1.4.1.311.10.3.5"
begin = datetime(2020, 1, 1, tzinfo=timezone.utc)
end = datetime(2045, 1, 1, tzinfo=timezone.utc)


def key():
    return rsa.generate_private_key(public_exponent=65537, key_size=2048)


def name(value):
    return x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, value)])


def cert(subject, public, issuer, private, serial, ca, tsa=False, expires=end):
    builder = (x509.CertificateBuilder().subject_name(subject).issuer_name(issuer)
               .public_key(public.public_key()).serial_number(serial)
               .not_valid_before(begin).not_valid_after(expires)
               .add_extension(x509.BasicConstraints(ca=ca, path_length=None), True)
               .add_extension(x509.KeyUsage(not ca, False, False, False, False, ca, ca,
                                             False, False), True))
    if tsa:
        builder = builder.add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.TIME_STAMPING]), True)
    elif not ca:
        builder = builder.add_extension(x509.ExtendedKeyUsage(
            [ExtendedKeyUsageOID.CODE_SIGNING, ObjectIdentifier(driver_eku)]), False)
    return builder.sign(private, hashes.SHA256()).public_bytes(serialization.Encoding.DER)


def crl(issuer, private, serial=None, expires=end):
    builder = x509.CertificateRevocationListBuilder().issuer_name(issuer).last_update(begin).next_update(expires)
    if serial is not None:
        builder = builder.add_revoked_certificate(
            x509.RevokedCertificateBuilder().serial_number(serial).revocation_date(begin).build())
    return builder.sign(private, hashes.SHA256()).public_bytes(serialization.Encoding.DER)


def attribute(attr, value):
    return seq(attr, tlv(0x31, value))


def timestamp(signature, private, issuer, tsa_der):
    policy = oid("2a0304")
    tst_type = oid("2a864886f70d0109100104")
    imprint = seq(sha256, tlv(4, hashlib.sha256(signature).digest()))
    tst = seq(tlv(2, b"\x01"), policy, imprint, tlv(2, b"\x07"), tlv(0x18, b"20201201120405.125Z"))
    ess = seq(seq(seq(tlv(4, hashlib.sha256(tsa_der).digest()))))
    attrs = b"".join(sorted([attribute(oid("2a864886f70d010903"), tst_type),
                             attribute(oid("2a864886f70d010904"), tlv(4, hashlib.sha256(tst).digest())),
                             attribute(oid("2a864886f70d010910022f"), ess)]))
    encrypted = private.sign(tlv(0x31, attrs), padding.PKCS1v15(), hashes.SHA256())
    si = seq(tlv(2, b"\x01"), seq(issuer.public_bytes(), tlv(2, b"\x07")), sha256,
             tlv(0xa0, attrs), rsa_id, tlv(4, encrypted))
    data = seq(tlv(2, b"\x03"), tlv(0x31, sha256), seq(tst_type, tlv(0xa0, tlv(4, tst))),
               tlv(0xa0, tsa_der), tlv(0x31, si))
    return seq(signed_data, tlv(0xa0, data))


def cms(file_hash, signer, issuer, certificates, nested=None, valid=True, catalog=False, decoy=False, stamp=None):
    pe = seq(oid("2b06010401823702010f"), seq(tlv(3, b"\x00"), tlv(0xa2, tlv(0x80, b""))))
    content = pe + seq(sha256, tlv(4, file_hash))
    content_type = indirect
    if catalog:
        content_type = oid("2b0601040182370a01")
        member = seq(tlv(4, file_hash), tlv(0x31, attribute(indirect, seq(content))))
        if decoy:
            member = seq(tlv(4, file_hash), tlv(0x31, attribute(oid("2a03"), tlv(4, file_hash))))
        content = (seq(oid("2b0601040182370c0101")) + tlv(4, bytes(16)) + tlv(0x17, b"200101000000Z") +
                   seq(oid("2b0601040182370c0103"), tlv(5, b"")) + seq(member))
    attrs = sorted([attribute(oid("2a864886f70d010903"), content_type),
                    attribute(oid("2a864886f70d010904"), tlv(4, hashlib.sha256(content).digest()))])
    signed = b"".join(attrs)
    signature = signer.sign(tlv(0x31, signed), padding.PKCS1v15(), hashes.SHA256())
    if not valid:
        signature = bytes([signature[0] ^ 1]) + signature[1:]
    version = tlv(2, b"\x01")
    signer_id = seq(issuer.public_bytes(), tlv(2, b"\x05"))
    unsigned = tlv(0xa1, attribute(oid("2b060104018237020401"), nested)) if nested else b""
    if stamp:
        unsigned = tlv(0xa1, attribute(oid("2b060104018237030301"), stamp(signature)))
    info = seq(version, signer_id, sha256, tlv(0xa0, signed), rsa_id, tlv(4, signature), unsigned)
    envelope = seq(version, tlv(0x31, sha256), seq(content_type, tlv(0xa0, seq(content))),
                   tlv(0xa0, certificates), tlv(0x31, info))
    return seq(signed_data, tlv(0xa0, envelope))


def image(machine):
    # A single read-only data section. No executable section or driver code.
    data = bytearray(1024)
    data[:2] = b"MZ"
    struct.pack_into("<I", data, 60, 128)
    data[128:132] = b"PE\0\0"
    struct.pack_into("<HHIIIHH", data, 132, machine, 1, 0, 0, 0, 240, 2)
    opt = 152
    struct.pack_into("<H", data, opt, 0x20b)
    struct.pack_into("<II", data, opt + 32, 4096, 512)
    struct.pack_into("<II", data, opt + 56, 8192, 512)
    struct.pack_into("<I", data, opt + 108, 16)
    data[392:400] = b".rdata\0\0"
    struct.pack_into("<IIII", data, 400, 512, 4096, 512, 512)
    struct.pack_into("<I", data, 428, 0x40000040)
    return data, opt + 64, opt + 144


def vectors(machine):
    root, other, ca, leaf = key(), key(), key(), key()
    rn, on, cn, ln = map(name, ["test root", "other root", "cross-signed CA", "publisher"])
    root_der = cert(rn, root, rn, root, 1, True)
    dead_end = cert(cn, ca, on, other, 3, True)
    ca_der = cert(cn, ca, rn, root, 4, True)
    leaf_der = cert(ln, leaf, cn, ca, 5, False)
    bag = leaf_der + dead_end + ca_der
    raw, checksum, directory = image(machine)
    digest = hashlib.sha256(raw[:checksum] + raw[checksum+4:directory] + raw[directory+8:]).digest()

    def wrap(sig):
        length = len(sig) + 8
        table = struct.pack("<IHH", length, 0x200, 2) + sig + bytes(-length % 8)
        head = bytearray(raw)
        struct.pack_into("<II", head, directory, len(head), len(table))
        return head + table

    primary = cms(digest, leaf, cn, bag)
    wrong_digest = cms(bytes(32), leaf, cn, bag)
    nested = wrap(cms(digest, leaf, cn, bag, primary, valid=False))
    tsa = key()
    tsa_der = cert(name("test TSA"), tsa, rn, root, 7, False, tsa=True)
    historical = cert(ln, leaf, cn, ca, 5, False, expires=datetime(2021, 1, 1, tzinfo=timezone.utc))
    historical_bag = historical + ca_der
    def mint(sig):
        return timestamp(sig, tsa, rn, tsa_der)
    altered = bytearray(nested)
    altered[600] ^= 1
    return dict(anchor=root_der, pin=hashlib.sha256(leaf_der).digest(), pe_digest=digest,
                crl_root=crl(rn, root), crl_ca=crl(cn, ca), revoked=crl(cn, ca, 5),
                wrong_key_crl=crl(cn, other), expired=crl(cn, ca, expires=datetime(2021, 1, 1, tzinfo=timezone.utc)),
                primary=wrap(primary), nested=nested, altered=altered,
                raw_pe=raw, catalog=cms(digest, leaf, cn, bag, catalog=True),
                decoy=cms(digest, leaf, cn, bag, catalog=True, decoy=True),
                revoked_ca=crl(rn, root, 4),
                tsa_pin=hashlib.sha256(tsa_der).digest(), historical_pin=hashlib.sha256(historical).digest(),
                stamped=wrap(cms(digest, leaf, cn, historical_bag, stamp=mint)),
                wrong_imprint=wrap(cms(digest, leaf, cn, historical_bag, stamp=lambda _: mint(b"other signature"))),
                mixed=wrap(cms(digest, leaf, cn, bag, wrong_digest, valid=False)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--arch", choices=["x64", "arm64"], default="x64")
    parser.add_argument("--image", type=Path, help="also emit the exact nested-signed PE for the isolated loader fixture")
    args = parser.parse_args()
    cases = vectors(0x8664 if args.arch == "x64" else 0xaa64)
    with args.output.open("x", encoding="ascii") as out:
        for label, value in cases.items():
            print(f"static const UCHAR {label}[] = {{", file=out)
            for pos in range(0, len(value), 16):
                print("    " + ", ".join(f"0x{x:02x}" for x in value[pos:pos+16]) + ",", file=out)
            print("};", file=out)
    if args.image is not None:
        with args.image.open("xb") as out:
            out.write(cases["nested"])


if __name__ == "__main__":
    main()
