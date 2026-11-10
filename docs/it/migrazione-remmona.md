# Migrazione da Remmona

Scampi è separato dall'installazione Python Remmona. Il comando di migrazione
legge i vecchi file, scrive i nuovi file Scampi e lascia intatto il database
Python.

## Prima di migrare

1. Chiudi Remmona e Scampi.
2. Fai un backup personale delle directory dati e config di Remmona.
3. Controlla i percorsi:

```bash
scampi-cli paths
```

Percorsi predefiniti:

| Piattaforma | Dati Remmona | Config Remmona |
|---|---|---|
| Linux | `~/.local/share/Remmona/` | `~/.config/Remmona/` |
| Windows | `%APPDATA%\Remmona\` | `%APPDATA%\Remmona\` |

## Esegui la migrazione

```bash
scampi-cli migrate
```

L'output indica:

- se le impostazioni sono state migrate, create o già caricate
- conteggi di connessioni, gruppi, tag e collegamenti importati
- il backup con timestamp del database legacy
- il percorso del nuovo `scampi.db`

### Percorsi personalizzati

```bash
scampi-cli migrate \
  --legacy-data-dir /backup/Remmona \
  --legacy-config-dir /backup/Remmona-config \
  --target-data-dir ~/.local/share/Scampi \
  --target-config-dir ~/.config/Scampi
```

Usa percorsi assoluti. Le directory di destinazione vengono create se mancanti.

## Cosa viene importato

### Database

Il `remmona.db` legacy viene aperto in sola lettura. Scampi ne crea prima una
copia con nome simile a `remmona.db.bak-20261109-183000`, poi importa:

- gruppi, inclusi parent ID e colori
- tag e collegamenti connessione-tag
- connessioni, inclusi jump host, ID Bitwarden, impronte host, campi RDP,
  timestamp e campi di errore
- colonne pinned/dashboard quando presenti

Le nuove colonne mancanti nello schema vecchio vengono aggiunte dal target; lo
importer applica default sicuri. L'import sostituisce le tabelle di destinazione
in una transazione: rieseguirlo non duplica le righe.

### Impostazioni

`Remmona.conf` (QSettings INI su Linux) viene convertito in `config.toml`. Le
chiavi supportate includono tema, dimensione finestra, splitter, conferma
eliminazione e impostazioni Bitwarden URL/email/SSL. Le chiavi sconosciute vengono
ignorate.

La migrazione impostazioni è one-way e avviene solo se `config.toml` non esiste.
Se Scampi ha già impostazioni, `migrate` le segnala come caricate e non le
sovrascrive.

`sync_token` non viene copiato da un file INI a TOML: i segreti non devono stare
in configurazione plain text. Se Remmona lo aveva nel keyring, il livello
credenziali Rust legge il servizio legacy su richiesta.

### Ripristino sessioni

Se `last_session.json` esiste nella config legacy e il target non ne ha già uno,
`scampi-cli migrate` lo copia nella config Scampi. Al successivo avvio le
connessioni SSH possono essere riaperte, chiedendo le credenziali mancanti.

Un file di sessione Scampi esistente viene mantenuto. Rimuovilo prima della
migrazione se vuoi sostituirlo con la lista Remmona.

### Credenziali keyring

Password e passphrase usano gli stessi nomi account di Remmona. Scampi legge
prima il servizio `scampi`; in caso di miss legge il servizio legacy `remmona`,
copia il valore in avanti e lascia la voce legacy. Le connessioni importate
funzionano quindi senza reinserire le password salvate.

Se il keyring non è disponibile, le connessioni funzionano ma Scampi chiede
password o passphrase al momento della connessione.

## Cosa non viene importato

- `sync_token` plain text dal file QSettings INI.
- QSettings nel registry Windows. Vedi la nota Windows.
- Stato runtime di RDP/SFTP e tunnel attivi.

## Nota Windows

Remmona usa Qt `QSettings("Remmona", "Remmona")`. Su Windows questa API usa
normalmente il registry. `scampi-cli migrate` importa `Remmona.conf` se presente,
ma non legge il registry.

Database e credenziali keyring migrano comunque. Reinserisci le poche preferenze
interfaccia (tema, dimensione finestra, splitter, conferma) in Scampi se il file
INI manca. La guida dichiara esplicitamente questo limite invece di leggere valori
registry senza una codifica testata.

## Verifica

```bash
scampi-cli paths
scampi-cli list
scampi-cli settings
```

`list` stampa ID connessione, utente, host, protocollo e nome. Avvia Scampi e
prova una connessione SSH non di produzione prima degli host di produzione.

## Rollback

L'installazione Python non viene modificata. Per abbandonare una migrazione
Scampi:

1. Chiudi Scampi.
2. Sposta o elimina le directory dati/config Scampi (non quelle Remmona).
3. Esegui di nuovo `scampi-cli migrate` da un backup scelto, se necessario.

Eliminare `scampi.db` non tocca il database Remmona o i suoi backup.

## Risoluzione problemi

### “legacy database does not exist”

Il percorso è errato o Remmona non ha creato un database lì. Controlla
`scampi-cli paths` e passa `--legacy-data-dir` esplicitamente.

### “missing required table: connections”

Il file selezionato non è un database Remmona. Non puntare l'importer a un file
SQLite arbitrario.

### Le impostazioni non sono state importate

Esiste già un `config.toml` Scampi. Spostalo altrove e riprova, oppure modifica
direttamente il TOML. Non eliminare la config Remmona.

### Le password vengono chieste di nuovo

Il keyring non è disponibile, oppure le vecchie voci usavano un nome account
diverso. Verifica Secret Service/libsecret su Linux.

### Il nuovo database è vuoto

La migrazione segnala “legacy DB not found” se il file manca. Controlla la
directory legacy e riprova con `--legacy-data-dir` esplicito.
