# Mail: signing in with Google and Microsoft (2026-12-18)

Mail can sign in to Gmail and Outlook.com the way the providers want: in the browser, with OAuth 2.0.
It is built and tested against stand-in servers. What it still needs is G4 Linux's own registration with
each provider: a client ID that says "this is G4 Linux Mail". Only Dylan can make those, with his
accounts. The steps are below. Until then `oauth.conf` ships empty:
- Google accounts use app passwords (the sheet with the three steps).
- Outlook.com accounts are told "Outlook sign-in arrives in an update."

Never use another program's client ID (Thunderbird's, for example). It breaks the providers' terms, and
they can switch it off for everyone.

## How it works
- **Adding an account:** for a Gmail or Outlook.com address (or one at your own domain whose mail Google
  or Microsoft keeps), the form shows "Sign in with Google…" or "Sign in with Microsoft…". There is no
  password field.
  - Mail listens on 127.0.0.1 at a port the system picks.
  - It opens the provider's page in the default browser. That is Browser, never a view inside Mail,
    which Google refuses.
  - The sheet says "Finish signing in in Browser…", with Open the Page Again and Cancel.
- **PKCE (RFC 7636, S256) and loopback (RFC 8252):**
  - A random verifier is made, and only its SHA-256 goes to the provider.
  - A random `state` comes back with the code. A request to the port without Mail's state is refused,
    and Mail keeps waiting.
  - The code and the verifier are exchanged for tokens over Mail's own TLS (tls.c, OpenSSL). No new
    library is used: the JSON reader is 80 lines in oauth.c.
- **Tokens:**
  - The refresh token is kept where passwords are: the login keychain, labelled "Mail sign-in (Google)".
  - Access tokens (an hour each) stay in memory, and are made again two minutes before they run out.
  - If a server refuses a token Mail had kept, Mail gets a fresh one and tries once more.
  - Microsoft's refresh tokens change with each use; Mail keeps the newest.
- **On the wire:** SASL XOAUTH2 for IMAP and SMTP, which both providers take. OAUTHBEARER (RFC 7628) is
  used where a server offers only that.
  - A refused token is answered as the RFCs say: an empty line for XOAUTH2, ^A for OAUTHBEARER.
- **When the sign-in ends** (access revoked at the provider, or the refresh token expired), Mail shows
  "Sign in to Google again." with a "Sign in with Google…" button. In Preferences, such an account shows
  "Signed in with Google" and a Sign In Again… button.
- **Logging:** nothing is logged: no token, no code, no verifier. The tests check Mail's debug log for
  this.
- **Files:**
  - apps/mail/oauth.c is new.
  - imap.c and smtp.c gain the token mechanisms.
  - account.c gains `account_imap_connect` and `account_smtp`.
  - prefs.c gains the sheets.
  - apps/mail/oauth.conf is installed as /usr/share/g4linux/mail/oauth.conf.

## Google: what Dylan does

**Which account owns it.** Use one Google account to own the project for good. It could be a new Gmail
address used only for G4 Linux, or a Google Workspace account at g4linux.com. Turn on 2-Step Verification
for it.

1. **Project.**
   - Go to https://console.cloud.google.com and open the project picker (top left).
   - Choose New project, name it **G4 Linux Mail**, and click Create. No organisation is needed.
2. **Gmail API.**
   - Go to APIs & Services → Library → Gmail API → Enable.
   - Mail doesn't call this API: IMAP and SMTP don't need it. Enabling it makes the mail scope appear in
     the lists below.
3. **Google Auth Platform** (the menu entry; it used to be "OAuth consent screen"). Click Get started:
   - **App name:** `G4 Linux Mail`. This is what people see on Google's page. Don't use "Gmail" or
     "Google" in the name.
   - **User support email:** yours.
   - **Audience:** External.
   - **Contact information:** your email.
   - Agree to the Google API Services User Data Policy, then click Create.
4. **Branding:**
   - **App home page:** a page on g4linux.com about Mail, for example `https://g4linux.com/mail`.
     Google's rule: it can't be only a sign-in page.
   - **Privacy policy:** for example `https://g4linux.com/privacy`. It must say what Mail does with
     Google data:
     - Mail fetches and sends mail directly between Google and your Mac.
     - The sign-in is kept in the login keychain on your Mac.
     - Nothing goes to G4 Linux or to anyone else.
     - Mail uses the data only to show and send your mail.
   - **Authorized domains:** `g4linux.com`.
   - **App logo:** leave it out for now. A logo needs its own review.
5. **Data Access** → Add or remove scopes:
   - Under "Manually add scopes", paste `https://mail.google.com/`.
   - Click Add to table, then Update, then Save.
   - It appears under restricted scopes. It is the only scope Google offers for IMAP and SMTP.
6. **Audience:**
   - Leave the publishing status as **Testing**.
   - Under Test users, click Add users and add your own Gmail address and each tester's. Up to 100.
7. **Clients** → Create client:
   - **Application type:** **Desktop app**.
   - **Name:** `G4 Linux Mail`.
   - Click Create. Copy the **Client ID** (ends in `.apps.googleusercontent.com`) and the **Client
     secret** (starts `GOCSPX-`), or download the JSON.
   - There are no redirect URIs to enter. A Desktop client takes `http://127.0.0.1:PORT`, which is what
     Mail sends.
8. **oauth.conf.** Put them into `apps/mail/oauth.conf`:
   ```
   [google]
   ClientID=…apps.googleusercontent.com
   ClientSecret=GOCSPX-…
   ```
   About the "secret": Google's own guide says "Desktop apps are public clients and cannot keep secrets
   confidential. Always use PKCE."
   - It identifies the program; it doesn't protect anything. PKCE does that.
   - It can go in the public repository and on the disc, as it does for every open-source mail program.
   - If GitHub's push protection stops the push because it recognises a Google client secret, allow it.
     For a desktop client the value is public by design.
9. **Try it.**
   - Build Mail with the filled-in oauth.conf. Before a release you can also point Mail at a copy:
     `G4_MAIL_OAUTH_CONF=/path/oauth.conf g4-mail`.
   - Add Account → Google → your address → **Sign in with Google…**.
   - Google shows "Google hasn't verified this app". Choose Continue (only test users can).
   - Allow Mail to "read, compose, send and permanently delete all your email from Gmail". That is how
     Google words `https://mail.google.com/`, and IMAP needs it.
   - Browser shows "Mail is signed in". Mail adds the account and gets your mail.
10. **Testing lasts seven days.** While the app is in Testing, Google ends every sign-in seven days after
    consent. Mail then shows "Sign in to Google again", and one click fixes it. Verification (below) ends
    this.

### Going public (Verification Center)
`https://mail.google.com/` is a restricted scope. To take the app out of Testing for everyone, Google
asks for:
- **Domain ownership of g4linux.com**, by a project owner:
  - In Google Search Console, add a Domain property for g4linux.com.
  - Google gives a TXT record. Add it in Vercel's DNS for g4linux.com, then click Verify.
- **The home page and privacy policy** above, linked from each other and from the consent screen.
- **A scope justification.** For example: "G4 Linux Mail is a desktop email program. It reads and sends
  the user's mail over IMAP and SMTP, which require https://mail.google.com/; there is no narrower scope
  for IMAP or SMTP. Mail data goes only between Google and the user's computer."
- **A demo video** (unlisted on YouTube) of the whole flow in Mail:
  - Add Account, the consent screen showing the scope, mail arriving, and a message sent.
  - Filmed on a G4 is perfect.
- **An annual security assessment (CASA)** by one of Google's authorised assessors. It costs money and
  takes weeks. Google's restricted-scope pages list no exemption for programs that keep data only on the
  user's computer. Plan for it, or ask Google during review.
- **Meanwhile:** Google's help lists a "limited audience" exemption for apps used by fewer than 100
  people, who click through the unverified-app screen. Check Audience → user cap before relying on it.
  App passwords keep working for everyone else.

## Microsoft: what Dylan does

1. **Sign in.** Go to https://entra.microsoft.com with the Microsoft account that will own the
   registration. If Entra asks for a directory (tenant), make a free one, for example through a free
   Azure account. App registrations cost nothing.
2. **Register the app.** Go to Identity → Applications → **App registrations** → **New registration**:
   - **Name:** `G4 Linux Mail`.
   - **Supported account types:** **Accounts in any organizational directory (Any Microsoft Entra ID
     tenant - Multitenant) and personal Microsoft accounts (e.g. Skype, Xbox)**.
   - **Redirect URI:**
     - Platform: **Public client/native (mobile & desktop)**.
     - URI: `http://localhost`. Microsoft ignores the port for localhost, so Mail's random port matches.
       The portal won't take `http://127.0.0.1`, and `[::1]` isn't supported.
   - Click Register.
3. **Client ID.** Copy the **Application (client) ID** from Overview. Don't make a secret: Mail is a
   public client, and Certificates & secrets stays empty.
4. **Authentication.**
   - Check that `http://localhost` is listed under "Mobile and desktop applications".
   - Under Advanced settings, set **Allow public client flows** to **Yes**, then Save.
5. **API permissions** → Add a permission → **Microsoft Graph** → **Delegated permissions**:
   - Tick **IMAP.AccessAsUser.All**, **SMTP.Send** and **offline_access**, then click Add permissions.
   - Mail asks for them as `https://outlook.office.com/IMAP.AccessAsUser.All`,
     `https://outlook.office.com/SMTP.Send` and `offline_access`, as Microsoft's IMAP guide says.
   - Personal accounts consent themselves. At work or school, an admin may have to approve.
6. **oauth.conf:**
   ```
   [microsoft]
   ClientID=xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx
   Tenant=common
   ```
   `common` takes personal and work or school accounts. `consumers` would take only Outlook.com,
   Hotmail and Live.
7. **Branding & properties:**
   - Home page, privacy statement and terms URLs on g4linux.com.
   - **Publisher domain** g4linux.com. Microsoft gives a JSON file or a DNS record to prove it.
8. **Publisher verification**, for work and school accounts:
   - Join the Microsoft AI Cloud Partner Program (free) and link its Partner ID under Branding &
     properties → Publisher verification. The consent screen then shows a blue "verified" badge.
   - Without it, Outlook.com personal accounts can still consent (with a warning). Many organisations
     don't let their people consent to unverified multitenant apps.
9. **Try it.** Add Account → Outlook.com → your address → **Sign in with Microsoft…**. If Outlook.com
   refuses IMAP after signing in, the account must allow it: outlook.com → Settings → Mail → Forwarding
   and IMAP → "Let devices and apps use IMAP". Mail's message says so.

## Testing without real accounts
`bin/forge run scripts/tests/mail-app-password.sh test` runs everything in the forge VM against stand-ins:
- scripts/tests/mail-fake-provider.py:
  - Gmail's and Outlook's IMAP and SMTP, with their own refusals.
  - A fake Google and Microsoft sign-in that checks the client ID, the redirect, PKCE, the scope and
    Google's access_type.
  - Refresh tokens, with Microsoft's rotation.
  - Admin switches: expire, revoke, deny, hang.
- scripts/tests/mail-fake-browser.py: the browser, as the test home's default for https. It refuses to
  open anything but localhost.

`mail-test oauth` covers:
- the whole sign-in for both providers;
- XOAUTH2, and OAUTHBEARER where it's all that's offered;
- a refused token refreshed once, and one refreshed ahead of time;
- a revoked one leading to "sign in again" (also through the worker), then signing in again;
- Microsoft's rotating refresh tokens;
- a denied consent;
- a request with someone else's state refused while Mail keeps waiting;
- Cancel: no answer, and the port closed.

`mail-test oauth-off` checks what happens with oauth.conf empty. The window's sheets are in
out/mail/oauth-*.png.
