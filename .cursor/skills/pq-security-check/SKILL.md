---
name: pq-security-check
description: Use when you add or change encryption, TLS, key exchange, signing, secrets, downloads of binaries, or dependencies that use crypto. Checks the post-quantum rule and fails closed.
---

# Post-quantum security check

## When to use

- Use this skill when a change touches encryption, TLS, key exchange, certificates, or signatures.
- Use it when a change downloads a binary, an archive, or a dependency over the network.
- Use it when a change reads, stores, or logs secrets.

## Required algorithms

- Key exchange: every key exchange must negotiate `X25519MLKEM768` (hybrid ML-KEM-768 + X25519) with TLS 1.3.
- Our endpoints require `X25519MLKEM768`. Our clients offer it first.
- Signing: hybrid ML-DSA, for example Ed25519 + ML-DSA-65. Both signatures must verify.
- Symmetric encryption: AES-256-GCM or ChaCha20-Poly1305.
- Checksums and hashes: SHA-512, SHA-384, or SHA-3 (never SHA-256 alone).

## Steps

1. Find each place where the change does a key exchange, a signature, or symmetric encryption.
2. Check that each place uses the required algorithms.
3. Check that a failed negotiation stops the connection. It must not fall back to classical crypto.
4. If a third-party service falls back to classical crypto, record it and flag it to Zachary Springer.
5. For a downloaded binary or archive, check a pinned SHA-512 (or SHA-384 / SHA-3; never SHA-256 alone). Check a hybrid ML-DSA signature when the approved fetch path provides one.
6. Search the diff for secrets. Do not print any secret that you find.

## Rules

- Never store a secret in the repository, a log, or a report.
- Read secrets from environment variables only.
- When a check fails or cannot run, fail closed and report it.
- Do not claim that a transport is post-quantum unless you verified the negotiated group.
