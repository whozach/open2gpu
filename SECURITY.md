# Security policy

Open2GPU is early, experimental software. It runs inside your game's process (a Vulkan layer, and later
modified graphics libraries), it uses pinned system memory, and its app writes diagnostics files. A
mistake in any of these can matter, so please tell us about security problems privately first.

## What to report here

Report a problem if Open2GPU itself could:

- run code or read or write files it should not (for example through the layer manifest, the app, a
  script in `scripts/` or `tools/`, or a patch we ship);
- leak private data in a diagnostics zip or a log: home folder paths, user or host names, e-mail
  addresses, account names, hardware serials, tokens (the app is meant to remove these; a miss is a
  security bug);
- let another program on the same computer use Open2GPU's memory, shared files or sockets to read or
  change a game's frames or data;
- crash or hang the display, the driver or the whole machine in a way a normal user can trigger;
- ship, in a release file or the source tree, a key, a password, a token or a private file.

## What not to report here

- **Anti-cheat.** Reports, questions and pull requests about hiding from, spoofing or bypassing
  anti-cheat are closed without discussion. Bans, kicks and refused game starts are known risks (see
  "Warning" in the [README](README.md#warning)), not security bugs.
- **Problems of DXVK, vkd3d-proton, Wine, Proton, the NVIDIA driver, your game or your operating
  system.** Report those to their own projects. A problem that also happens without Open2GPU is theirs.
- **"It is slow" or "it crashes my game".** Use the normal issue tracker and read "Reporting a problem"
  in the README.
- Findings that need you to already control the computer (for example, an attacker who can already
  write to your home folder or to `/etc`).
- Results of automatic scanners with no working example.

## How to report

Use GitHub's **private** vulnerability reporting: on the repository's **Security** tab, choose
**Advisories**, then **Report a vulnerability**. Only you and the project see the report. No e-mail
address or name is needed beyond your GitHub account.

If the **Report a vulnerability** button is not there, open a public issue that only asks for a private
contact, with no details of the problem.

Do not put the details, an exploit, files or logs in a public issue, pull request or comment.

Please include:

- what you found and what it lets someone do;
- the Open2GPU version or commit, your Linux distribution and NVIDIA driver version;
- the shortest steps that show it (a small example is best);
- whether you already told anyone else.

Please **do not** send your real name or home paths unless you want them in our reply, and do not
send game files or other people's data.

## What to expect

This is a small volunteer project. Everything here is best effort, with no guaranteed reply time.

- We try to read every report and to tell you if we think it is not a security problem, and why.
- When we can, we fix in private, then publish the fix and say what changed. If you like, we credit you
  by the name you choose.
- Please give us reasonable time to fix a problem before you publish details. If we are silent, say so
  in the report and we will try to agree on a date.

## Supported versions

Only the latest commit on `main` gets fixes. There are no releases and no long-term versions yet.

## Testing rules for researchers

- Test only on your own computer, with your own cards.
- Do not test against other people's games, servers or accounts, and do not test with anti-cheat
  games.
- Do not publish or sell a working exploit before we have had a fair chance to fix it.
