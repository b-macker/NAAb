# Security Policy

## Our Commitment

The NAAb Language project takes security seriously. We are committed to maintaining the security and privacy of our users, and we actively work to identify and fix security vulnerabilities.

Every finding, fixed or open, is written up in [docs/open-investigations.md](docs/open-investigations.md) with how it was found and the test that holds it.

## Supported Versions

| Version | Supported          | Security Updates |
| ------- | ------------------ | ---------------- |
| 2.0.x   | :white_check_mark: | Yes (current) |
| < 2.0   | :x:                | No               |

## Reporting a Vulnerability

### How to Report

**DO NOT** open a public GitHub issue for security vulnerabilities.

Report it privately, through a GitHub Security Advisory:

**https://github.com/b-macker/NAAb/security/advisories/new**

### What to Include

Please include as much information as possible:

- **Description:** Clear description of the vulnerability
- **Impact:** What an attacker could achieve
- **Reproduction:** Step-by-step instructions to reproduce
- **Affected Versions:** Which versions are affected
- **PoC Code:** Proof-of-concept code (if applicable)
- **Suggested Fix:** Proposed fix (if you have one)
- **Your Name:** How you'd like to be credited (optional)

### Response Timeline

We commit to the following response times:

| Priority | Initial Response | Fix Target | Disclosure |
|----------|-----------------|------------|------------|
| **Critical** | 24 hours | 7 days | 30 days |
| **High** | 48 hours | 14 days | 60 days |
| **Medium** | 5 days | 30 days | 90 days |
| **Low** | 10 days | Next release | 120 days |

### What Happens Next

1. **Acknowledgment:** We'll acknowledge receipt within 24-48 hours
2. **Investigation:** We'll investigate and determine severity
3. **Updates:** We'll keep you informed of progress
4. **Fix:** We'll develop and test a fix
5. **Disclosure:** We'll coordinate disclosure with you
6. **Credit:** We'll credit you in release notes (if desired)

## Security Measures

What NAAb enforces on the programs it runs is described in [docs/SECURITY.md](docs/SECURITY.md) and, in detail, in the [security guide](docs/SECURITY_GUIDE.md). How NAAb itself is checked, on every pull request unless noted:

- **Sanitizers:** the test programs run under AddressSanitizer and UndefinedBehaviorSanitizer; the concurrency suites run under ThreadSanitizer.
- **Fuzzing:** a fixed set of generated programs, model replies and configurations on every pull request, and a longer grammar and libFuzzer run each night.
- **Static analysis:** CodeQL.
- **Supply chain:** dependencies pinned as submodules and checked against `DEPENDENCIES.lock`, a software bill of materials (SPDX and CycloneDX), secret scanning with Gitleaks, and vulnerability scanning with Grype.
- **Releases:** checksums for every archive, and a cosign signature for the Linux x86_64 binary.
- **Error messages:** a test scans every error text for bypass flags and other internals a refused program could use.

## Known Security Limitations

NAAb is a policy engine inside a language runtime, not a replacement for an operating-system sandbox. The full list, with what each limit means in practice, is [docs/GOVERNANCE-LIMITS.md](docs/GOVERNANCE-LIMITS.md). The ones to know first:

1. **Separate processes are confined on Linux only.** With `mode: enforce` and a kernel that has Landlock, shell, Node, PHP, Go and the other languages that run as separate processes are held to the same file rules as NAAb code. On macOS, Windows, an older kernel, or in audit mode they are not. `capabilities.shell.enabled: false` refuses them everywhere.
2. **Text checks can be evaded.** A check that reads source code can be avoided by code that builds its text while running. The capability gates and the sandbox do not depend on reading source.
3. **Whoever controls the environment controls the trusted keys**, unless a key is installed in the system store `/etc/naab/trusted-keys` (Linux and macOS).
4. **Not formally verified.**

For code you do not trust, run NAAb in a container or a virtual machine as well.

## Security Best Practices

### For Users

**Running programs you did not write:**
1. Run them in a container or virtual machine
2. Start from `naab-lang init --governance-preset strict`, and allow only the languages, paths and hosts the program needs
3. Set `capabilities.shell.enabled: false` unless the program needs another process
4. Sign `govern.json` and keep the private key off the machine that runs the program
5. Keep NAAb updated

**Writing NAAb programs:**
1. Read secrets from the environment, never from the source
2. Name untrusted sources and protected sinks in `taint_tracking`
3. Validate data before it goes into a polyglot block

### For Contributors

**Code Security:**
1. **Follow Guidelines:** See [CONTRIBUTING.md](CONTRIBUTING.md)
2. **Testing:** Add a test that fails without your fix
3. **Error text:** Run `bash tests/security/test_error_msg_leaks.sh` after changing any error message

**Reporting:**
1. **Security Issues:** Use private reporting (see above)
2. **Regular Issues:** Use GitHub issues for non-security bugs
3. **Questions:** Use GitHub Discussions for questions

## Security Contacts

- **GitHub Security:** https://github.com/b-macker/NAAb/security
- **Project Lead:** https://github.com/b-macker

## Security Updates

### Notification Channels

Stay informed about security updates:

1. **GitHub Security Advisories:** https://github.com/b-macker/NAAb/security/advisories
2. **Release Notes:** Check release notes for security fixes
3. **GitHub Watch:** Watch the repository for release notifications

### Update Process

**For Users:**
```bash
# Check current version
naab-lang --version

# Download the latest release
wget https://github.com/b-macker/NAAb/releases/latest/download/naab-linux-x86_64.tar.gz
wget https://github.com/b-macker/NAAb/releases/latest/download/naab-linux-x86_64.tar.gz.sha256
sha256sum -c naab-linux-x86_64.tar.gz.sha256
```

**Verify the signature.** The bare Linux x86_64 binary is signed as well:

```bash
wget https://github.com/b-macker/NAAb/releases/latest/download/naab-lang
wget https://github.com/b-macker/NAAb/releases/latest/download/naab-lang.sig
wget https://github.com/b-macker/NAAb/releases/latest/download/naab-lang.pem

# Verify with cosign: the signature must come from this repository's release
# workflow, run for a version tag
cosign verify-blob naab-lang \
  --signature naab-lang.sig \
  --certificate naab-lang.pem \
  --certificate-identity-regexp='^https://github\.com/b-macker/NAAb/\.github/workflows/(release|supply-chain)\.yml@refs/tags/v[0-9]' \
  --certificate-oidc-issuer="https://token.actions.githubusercontent.com"
```

The certificate names the workflow that signed: `release.yml` from v2.0.3 on, `supply-chain.yml` for v2.0.2 and earlier (observed in v2.0.2's certificate: `https://github.com/b-macker/NAAb/.github/workflows/supply-chain.yml@refs/tags/v2.0.2`). Name this repository in the identity: a pattern such as `.*github.com.*` also accepts a signature made by any other repository's workflow.

## Vulnerability Disclosure Policy

### Coordinated Disclosure

We practice **coordinated disclosure**:

1. **Private Reporting:** Report vulnerabilities privately
2. **Investigation:** We investigate and develop fixes
3. **Coordination:** We coordinate disclosure timing with you
4. **Public Disclosure:** We publish advisory after fix is released
5. **Credit:** We credit researchers (if desired)

### Disclosure Timeline

- **Critical:** 30 days after fix release
- **High:** 60 days after fix release
- **Medium:** 90 days after fix release
- **Low:** Next major release

We may request extended timelines for complex issues.

### Public Disclosure

Public advisories include:

- Vulnerability description
- Affected versions
- Fixed versions
- Mitigation steps
- Credit to researcher
- CVE identifier (if applicable)

## Bug Bounty

There is no bounty program. We credit researchers in the release notes, thank them publicly if they wish, and put critical fixes first.

## Security Hall of Fame

We recognize security researchers who have helped improve NAAb's security:

**Thank you to all researchers who help keep NAAb secure!**

## Legal

### Safe Harbor

We support security research and will not pursue legal action against researchers who:

1. Make good faith efforts to comply with this policy
2. Report vulnerabilities privately and responsibly
3. Do not exploit vulnerabilities beyond proof-of-concept
4. Do not access or modify user data
5. Do not disrupt NAAb's availability

### Out of Scope

The following are **out of scope**:

- Denial of service attacks
- Social engineering
- Physical attacks
- Attacks requiring physical access
- Issues in third-party dependencies (report to them)
- Issues already disclosed publicly

### Third-Party Dependencies

If you find a vulnerability in one of our dependencies:

1. Report it to the dependency maintainers
2. Also notify us so we can track and update
3. We'll credit you if we release a NAAb security update

## Questions

For security-related questions:

- **Vulnerability Reports:** https://github.com/b-macker/NAAb/security/advisories/new
- **Non-Security Issues:** GitHub Issues
- **Discussions:** GitHub Discussions

## Resources

- **Security model:** [docs/SECURITY.md](docs/SECURITY.md)
- **Security guide:** [docs/SECURITY_GUIDE.md](docs/SECURITY_GUIDE.md)
- **Limits:** [docs/GOVERNANCE-LIMITS.md](docs/GOVERNANCE-LIMITS.md)
- **Language Reference:** [The NAAb Book](docs/book/)
- **Contributing:** [CONTRIBUTING.md](CONTRIBUTING.md)

---

**Thank you for helping keep NAAb and its users safe!**
