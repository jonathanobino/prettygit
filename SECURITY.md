# Security policy

PrettyGit is a local, read-only terminal Git viewer. It treats repository
data as untrusted, invokes Git without a shell, does not write repository
state and bounds captured output and memory. Security reports are welcome.

## Supported versions

PrettyGit is in stable 1.0 maintenance. Security fixes target the `main`
branch and the latest tagged release (`v1.0.x`). Older tags and release lines
may not receive fixes; when reporting an issue, include the version or
commit you tested.

## Reporting a vulnerability

Do not open a public issue or pull request for a vulnerability.

Use GitHub's private vulnerability reporting through the repository's
Security tab:

1. Open https://github.com/jonathanobino/prettygit/security/advisories/new
   (or the repository's **Security** tab and **Report a vulnerability**).
2. Provide a clear description and the affected version or commit from
   `prettygit --version`, operating system, terminal, reproduction steps or
   a minimal synthetic fixture, and the expected and actual behavior.
3. Describe the security impact and any suggested fix or mitigation.
4. Do not attach private repository data, credentials or other secrets. Use
   synthetic repositories and minimal test cases.

If the private reporting form is unavailable, open a minimal public issue
asking for a private contact channel without disclosing vulnerability details.

The maintainer will acknowledge the report as soon as practical, investigate
it and coordinate a fix and disclosure timeline with you. This is a small
project with no bug bounty program; please allow time for a fix before
public disclosure.

## Scope

In scope are vulnerabilities in PrettyGit itself, including:

- Terminal escape or control-sequence injection caused by repository content.
- Git command or argument injection, or any way repository content can cause
  PrettyGit to modify files, the index, refs, config or remote state.
- Crashes, memory corruption, out-of-bounds access or definite leaks reachable
  from malformed repository data or Git output.
- Bypasses of the documented output, patch, file or line limits that cause
  unbounded memory use.
- Unsafe handling of the clipboard or other external helper commands.

Out of scope are vulnerabilities in Git, ncurses, the terminal emulator or the
operating system; issues that require a malicious Git installation, hooks,
configuration or an already compromised local environment; and pre-existing
exposed credentials in a user's repository. PrettyGit is not a sandbox
against untrusted local tools. Only test repositories and systems you own or
have permission to use.
