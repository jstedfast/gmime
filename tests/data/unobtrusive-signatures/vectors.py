"""Generate and check two proposed byte-level vectors: python3 vectors.py OUTPUT_DIR"""

import base64
import hashlib
from pathlib import Path
import subprocess
import sys


CRLF = b"\r\n"
FROM = b"From: MimeKit UnitTests <mimekit@example.com>\r\n"
OUTER = FROM + b"Subject: Example\r\nMIME-Version: 1.0\r\n"
OPEN = b"\r\n\r\n--outer\r\n"
CLOSE = b"\r\n--outer--\r\n"
SIGNED = (OUTER + b'Content-Type: multipart/signed; boundary=outer;\r\n'
          b' protocol="application/pkcs7-signature"; micalg=sha-256' + OPEN)
MIXED = OUTER + b"Content-Type: multipart/mixed; boundary=outer" + OPEN
SIG_PART = (b"\r\n--outer\r\nContent-Type: application/pkcs7-signature\r\n"
            b"Content-Transfer-Encoding: base64\r\n\r\n")
CERTS = Path(__file__).resolve().parent.parent / "smime"

VECTORS = {
    "no-final-newline": (
        FROM + b'Subject: Example\r\nContent-Type: text/plain; hp="clear"\r\n\r\nhello',
        CRLF,  # Proposed body-tail rule adds bytes that multipart/signed did not cover.
    ),
    "nested-padding": (
        FROM + b'Subject: Example\r\nContent-Type: multipart/mixed; boundary=inner; hp="clear"\r\n'
        b"\r\n--inner \t\r\nContent-Type: text/plain\r\n\r\nhello\r\n--inner--\t \r\n",
        b"",
    ),
}


def openssl(*args, data, check=True):
    """Use OpenSSL as an independent CMS implementation for draft-03 section 5.7."""
    return subprocess.run(["openssl", "cms", *args], input=data, capture_output=True, check=check)


def folded(signature):
    """Wrap the Base64 signature for the Sig field or MIME part (draft-03 section 4.2)."""
    encoded = base64.b64encode(signature)
    return CRLF.join(encoded[i:i + 64] for i in range(0, len(encoded), 64))


def classic(part, signature):
    """Frame the unchanged protected bytes as multipart/signed (RFC 1847 section 2.1)."""
    return SIGNED + part + SIG_PART + folded(signature) + CLOSE


def generate(directory, part, suffix):
    """Round-trip both envelopes and check the proposed draft-03 section 5.5 body tail."""
    directory.mkdir(parents=True, exist_ok=True)
    sig = openssl("-sign", "-binary", "-md", "sha256", "-noattr", "-outform", "DER",
                  "-signer", CERTS / "smime.crt", "-inkey", CERTS / "smime.key",
                  "-passin", "pass:no.secret", data=part).stdout
    original = classic(part, sig)
    verified = openssl("-verify", "-noverify", "-inform", "SMIME", data=original)
    if verified.stdout != part:
        raise ValueError("multipart/signed verifier extracted different bytes")

    payload, encoded = original[len(SIGNED):-len(CLOSE)].split(SIG_PART)
    detached = base64.b64decode(encoded.replace(CRLF, b""), validate=True)
    field = b"Sig: t=c; b=" + folded(detached).replace(CRLF, CRLF + b" ")
    mixed = MIXED + field + CRLF + payload + CLOSE

    # Remove the complete folded Sig and the outer delimiter's CRLF, not a body CRLF.
    field, extracted = mixed[len(MIXED):-len(CLOSE)].split(CRLF + b"From:", 1)
    extracted = b"From:" + extracted
    recovered = base64.b64decode(field[len(b"Sig: t=c; b="):].replace(CRLF + b" ", b""), validate=True)
    if extracted != part or classic(extracted, recovered) != original:
        raise ValueError("envelope round trip changed the protected part or signature")

    canonical = extracted + suffix
    canonical_file = directory / "proposed-canonical.bin"
    canonical_file.write_bytes(canonical)
    result = openssl("-verify", "-binary", "-noverify", "-inform", "DER",
                     "-content", canonical_file, data=recovered, check=False)
    if result.returncode and b"verification failure" not in result.stderr.lower():
        raise RuntimeError(result.stderr.decode())
    if (result.returncode == 0) != (not suffix):
        raise ValueError("unexpected signature verification result for proposed canonical bytes")

    for name, data in [("multipart-signed.eml", original), ("unobtrusive.eml", mixed),
                       ("protected.bin", part), ("signature.der", sig)]:
        (directory / name).write_bytes(data)
    print(f"{directory.name}: protected {len(part)} bytes {hashlib.sha256(part).hexdigest()}; "
          f"canonical {len(canonical)} bytes {hashlib.sha256(canonical).hexdigest()}; "
          f"signature {'does not verify' if suffix else 'verifies'} over proposed canonical bytes")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    for name, (part, suffix) in VECTORS.items():
        generate(Path(sys.argv[1]) / name, part, suffix)
