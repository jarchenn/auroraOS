"""Writes initramfs/system/share/locale/de.cat (2.4) with real tab separators."""
from pathlib import Path

DE = [
    # menu bar and menus (display server)
    ("Apps", "Programme"), ("About Aurora", "Über Aurora"), ("Settings...", "Einstellungen..."),
    ("Welcome Guide", "Willkommen"), ("Dark Appearance", "Dunkles Erscheinungsbild"),
    ("Light Appearance", "Helles Erscheinungsbild"), ("Sleep", "Ruhezustand"), ("Log Out", "Abmelden"),
    ("Restart", "Neu starten"), ("Shut Down", "Ausschalten"),
    ("Show On-Screen Keyboard", "Bildschirmtastatur einblenden"),
    ("Hide On-Screen Keyboard", "Bildschirmtastatur ausblenden"),
    ("Minimize", "Minimieren"), ("Close Window", "Fenster schließen"), ("Next Window", "Nächstes Fenster"),
    ("Snap Left", "Links andocken"), ("Snap Right", "Rechts andocken"), ("Tile Windows", "Fenster kacheln"),
    ("Next Desktop", "Nächster Schreibtisch"), ("Move to Next Desktop", "Auf nächsten Schreibtisch"),
    ("Notifications", "Mitteilungen"), ("Clear all", "Alle löschen"), ("No notifications", "Keine Mitteilungen"),
    ("Del: dismiss  Shift+Del: clear  Esc: close", "Entf: entfernen  Umschalt+Entf: alle  Esc: schließen"),
    # app names
    ("Terminal", "Terminal"), ("Files", "Dateien"), ("Notes", "Notizen"), ("Settings", "Einstellungen"),
    ("Images", "Bilder"), ("Calculator", "Rechner"), ("Code Editor", "Code-Editor"), ("Mail", "Mail"),
    ("Music", "Musik"), ("Search", "Suche"), ("System Monitor", "Aktivitätsanzeige"),
    # Files
    ("Locations", "Orte"), ("Home", "Privat"), ("System", "System"), ("Root", "Wurzel"),
    ("Snapshots", "Schnappschüsse"), ("Name", "Name"), ("Size", "Größe"), ("Kind", "Art"),
    ("Folder", "Ordner"), ("Image", "Bild"), ("Text", "Text"), ("Snapshot", "Schnappschuss"),
    ("Mounted", "Eingehängt"), ("mounted", "eingehängt"), ("Enter mounts it", "Eingabe hängt ihn ein"),
    ("Image (unreadable)", "Bild (nicht lesbar)"), ("%d item%s", "%d Objekt%s"), ("%d items%s", "%d Objekte%s"),
    (" (list truncated)", " (Liste gekürzt)"), ("Snapshot of /home, %u files, %s; %s", "Schnappschuss von /home, %u Dateien, %s; %s"),
    ("Image, %d x %d pixels, %s bytes, %s", "Bild, %d x %d Pixel, %s Byte, %s"), ("%s, %s bytes, %s", "%s, %s Byte, %s"),
    # Calculator
    ("Result", "Ergebnis"), ("Empty", "Leer"), ("Syntax error", "Syntaxfehler"),
    ("Division by zero", "Division durch null"), ("Out of range", "Außerhalb des Bereichs"),
    # System Monitor
    ("Processors", "Prozessoren"), ("Memory", "Speicher"), ("%s of %s KiB used", "%s von %s KiB belegt"),
    ("%u processes, %u threads, up %u:%02u:%02u", "%u Prozesse, %u Threads, seit %u:%02u:%02u"),
    ("PID", "PID"), ("User", "Benutzer"), ("CPU ms", "CPU ms"), ("Memory KiB", "Speicher KiB"),
    ("Threads", "Threads"), ("CPU time", "CPU-Zeit"), ("Processes", "Prozesse"),
    ("Sorted by %s (S)  Delete: end process  P: %s", "Sortiert nach %s (S)  Entf: Prozess beenden  P: %s"),
    ("pause", "anhalten"), ("resume", "fortsetzen"), ("Asked process %d to end", "Prozess %d wurde gebeten zu enden"),
    ("Cannot end process %d: %s", "Prozess %d kann nicht beendet werden: %s"),
    # Music
    ("Nothing playing", "Keine Wiedergabe"), ("Paused", "Angehalten"),
    ("Enter: play  Space: pause  N: next  B: previous  X: stop",
     "Eingabe: abspielen  Leertaste: Pause  N: weiter  B: zurück  X: stopp"),
    # Mail
    ("Mail account", "Mail-Konto"), ("Address", "Adresse"), ("Password", "Passwort"), ("IMAP server", "IMAP-Server"),
    ("SMTP server", "SMTP-Server"), ("Connect to (optional)", "Verbinden mit (optional)"), ("Save", "Sichern"),
    ("IMAP and SMTP over TLS. The password is kept in ~/.mailrc (only you can read it).",
     "IMAP und SMTP über TLS. Das Passwort liegt in ~/.mailrc (nur für dich lesbar)."),
    ("Tab: next field  Enter: save", "Tab: nächstes Feld  Eingabe: sichern"), ("Inbox", "Posteingang"),
    ("Enter: open  Ctrl+N: new message  F5: get mail  F2: account",
     "Eingabe: öffnen  Strg+N: neue Nachricht  F5: abrufen  F2: Konto"),
    ("From:", "Von:"), ("Date:", "Datum:"), ("To:", "An:"), ("Subject:", "Betreff:"), ("Message", "Nachricht"),
    ("Ctrl+R: reply  Escape: back to the inbox", "Strg+R: antworten  Esc: zurück zum Posteingang"),
    ("Tab: next field  Ctrl+Enter: send  Escape: discard", "Tab: nächstes Feld  Strg+Eingabe: senden  Esc: verwerfen"),
    ("(no subject)", "(kein Betreff)"), ("Getting mail...", "Mail wird abgerufen..."), ("Opening...", "Wird geöffnet..."),
    ("Sending...", "Wird gesendet..."), ("Sent.", "Gesendet."), ("Message discarded.", "Nachricht verworfen."),
    ("%d message", "%d Nachricht"), ("%d messages", "%d Nachrichten"),
    ("Fill in the address and both servers.", "Adresse und beide Server ausfüllen."),
    ("Cannot save ~/.mailrc", "~/.mailrc kann nicht gesichert werden"),
    # Settings (Region)
    ("Region", "Region"), ("Apps opened from now on use it.", "Ab jetzt geöffnete Programme verwenden sie."),
    # months (en-GB style dates; German uses numbers)
    ("Jan", "Jan."), ("Feb", "Feb."), ("Mar", "März"), ("Apr", "Apr."), ("May", "Mai"), ("Jun", "Juni"),
    ("Jul", "Juli"), ("Aug", "Aug."), ("Sep", "Sep."), ("Oct", "Okt."), ("Nov", "Nov."), ("Dec", "Dez."),
]

out = Path("initramfs/system/share/locale/de.cat")
lines = ["# Aurora UI strings, German (2.4). English TAB German; see user/gui/include/gui/i18n.h."]
for en, de in DE:
    assert "\t" not in en and "\t" not in de and en.count("%") == de.count("%"), en
    lines.append(f"{en}\t{de}")
out.write_bytes(("\n".join(lines) + "\n").encode("utf-8"))
print(f"{len(DE)} entries")
