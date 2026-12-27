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
| Windows | `%LOCALAPPDATA%\Remmona\` | `%LOCALAPPDATA%\Remmona\` (impostazioni nel registry) |

Su Linux vengono usate le directory minuscole `remmona` di prima di aprile 2026
quando quelle con l'iniziale maiuscola non esistono. Le directory di Scampi
`~/.local/share/Scampi` e `~/.config/Scampi` vengono rinominate in `scampi`
minuscolo al primo avvio.

## Esegui la migrazione

```bash
scampi-cli migrate
```

L'output indica:

- se le impostazioni sono state migrate, create o già caricate
- conteggi di connessioni, gruppi, tag e collegamenti importati
- la copia del database legacy salvata accanto a `scampi.db`
- il backup del precedente `scampi.db` se conteneva già dati
- il percorso del nuovo `scampi.db`

### Percorsi personalizzati

```bash
scampi-cli migrate \
  --legacy-data-dir /backup/Remmona \
  --legacy-config-dir /backup/Remmona-config \
  --target-data-dir ~/.local/share/scampi \
  --target-config-dir ~/.config/scampi
```

Usa percorsi assoluti. Le directory di destinazione vengono create se mancanti.
Nelle directory legacy non viene scritto nulla, quindi funziona anche una copia in
sola lettura. Un database illeggibile o non Remmona viene rifiutato prima di
scrivere qualunque cosa.

## Cosa viene importato

### Database

Il `remmona.db` legacy viene aperto in sola lettura. Scampi ne scrive prima una
copia consistente accanto a `scampi.db` (ad esempio
`~/.local/share/scampi/remmona.db.bak-20261109-183000`), poi importa:

- gruppi, inclusi parent ID e colori
- tag e collegamenti connessione-tag
- connessioni con i loro ID originali, inclusi jump host, ID Bitwarden, impronte
  host, campi RDP, timestamp e campi di errore
- colonne pinned/dashboard quando presenti

Le nuove colonne mancanti nello schema vecchio vengono aggiunte dal target; lo
importer applica default sicuri. L'import sostituisce le tabelle di destinazione
in una transazione: rieseguirlo non duplica le righe.

Sostituire significa perdere le connessioni create o modificate in Scampi dopo
l'ultimo import e le host key apprese nel frattempo. Se `scampi.db` contiene già
dati, `migrate` lo salva prima come `scampi.db.bak-<timestamp>` nella stessa
directory e ne stampa il percorso. Per riprendere quei dati, chiudi Scampi e
rinomina il backup in `scampi.db`.

### Impostazioni

`Remmona.conf` (QSettings INI su Linux) viene convertito in `config.toml`. Le
chiavi supportate includono tema, dimensione finestra, splitter, conferma
eliminazione e impostazioni Bitwarden URL/email/SSL. Le chiavi sconosciute vengono
ignorate.

La migrazione impostazioni è one-way e avviene solo se `config.toml` non esiste.
Se Scampi ha già impostazioni, `migrate` le segnala come caricate e non le
sovrascrive.

`sync_token` non viene copiato da un file INI a TOML e Scampi non lo usa: la
sincronizzazione Bitwarden passa dalla sessione della CLI `bw`.

### Ripristino sessioni

Se `last_session.json` esiste nella config legacy e il target non ne ha già uno,
`scampi-cli migrate` lo copia nella config Scampi. Al successivo avvio le
connessioni SSH possono essere riaperte, chiedendo le credenziali mancanti.

Un file di sessione Scampi esistente viene mantenuto. Rimuovilo prima della
migrazione se vuoi sostituirlo con la lista Remmona.

### Credenziali keyring

Password e passphrase usano gli stessi nomi account di Remmona. Scampi legge
prima il servizio `scampi`; in caso di miss legge il servizio legacy `remmona` e
copia il valore in avanti. Le connessioni importate funzionano quindi senza
reinserire le password salvate. Su Windows Scampi legge il formato usato lì da
Python `keyring` (`conn_1@remmona`, oppure `remmona` per l'ultima voce salvata).

Eliminare una password salvata o una connessione in Scampi elimina anche la voce
`remmona` corrispondente. Gli ID connessione vengono riutilizzati: una vecchia
password legacy potrebbe altrimenti essere proposta a una connessione nuova e
diversa con lo stesso ID.

Se il keyring non è disponibile, le connessioni funzionano ma Scampi chiede
password o passphrase al momento della connessione.

## Cosa non viene importato

- `sync_token` plain text dal file QSettings INI.
- QSettings nel registry Windows. Vedi la nota Windows.
- Stato runtime di RDP/SFTP e tunnel attivi.

## Nota Windows

Remmona usa Qt `QSettings("Remmona", "Remmona")`. Su Windows questa API usa il
registry (`HKEY_CURRENT_USER\Software\Remmona\Remmona`). `scampi-cli migrate`
importa `Remmona.conf` se presente, ma non legge il registry.

Database e credenziali keyring migrano comunque. Senza il file INI reinserisci in
Scampi: tema, dimensione finestra, splitter, conferma eliminazione e le
impostazioni Bitwarden URL, email, cloud e verifica SSL.

## Verifica

```bash
scampi-cli paths
scampi-cli list
scampi-cli settings
```

`list` stampa ID connessione, utente, host, protocollo e nome. Apre il database in
sola lettura, quindi si può puntare anche a un `remmona.db` con `--db`. Avvia
Scampi e prova una connessione SSH non di produzione prima degli host di
produzione.

## Rollback

L'installazione Python non viene modificata. Per abbandonare una migrazione
Scampi:

1. Chiudi Scampi.
2. Sposta o elimina le directory dati/config Scampi (non quelle Remmona).
3. Esegui di nuovo `scampi-cli migrate`, se necessario.

Eliminare `scampi.db` non tocca il database Remmona. La copia legacy e i backup
del database precedente stanno accanto a `scampi.db` e si possono eliminare una
volta verificata la migrazione.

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
