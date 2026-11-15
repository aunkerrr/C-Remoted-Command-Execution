# C-Remoted-Command-Execution

Applicazione client-server in C per eseguire comandi di shell remoti via socket TCP (`AF_INET`, `SOCK_STREAM`) su Linux.

- **Server (multithread):** ascolta su una porta TCP; per ogni connessione accettata crea un thread dedicato (`pthread_create`, detached), cosi' piu' client sono serviti in parallelo. Riceve il comando, lo esegue con `popen()` e rimanda lo stdout/stderr a blocchi di 4096 byte.
- **Client:** legge il comando da `stdin`, lo invia, stampa l'output ricevuto e chiude.

## File

| File | Contenuto |
|---|---|
| `server.c` | server multithread (socket, accept, thread per client, validazione, `popen`) |
| `client.c` | client |
| `common.h` | costanti e funzioni condivise (`send_all`, `parse_port`, `ErrorManagement`) |
| `Makefile` | `make` (server + client), `make vuln` (server vulnerabile), `make clean` |

## Compilazione e uso

```
make                      # produce ./server e ./client
./server [porta] [ip]     # default: 8080 su 127.0.0.1 (non avviare come root)
./client <ip> <porta>     # il comando si scrive su stdin
echo "ls -l" | ./client 127.0.0.1 8080
```

## Multithreading

- Il thread principale fa solo `accept4()`; ogni client e' gestito da `client_thread()`, che riceve il comando, lo esegue, risponde e chiude la connessione.
- Massimo `MAX_CLIENTS` (16) client contemporanei: il contatore `active_clients` e' protetto da un mutex (`clients_lock`). Oltre il limite il client riceve "server occupato".
- Timeout di 30 s in ricezione/invio (`SO_RCVTIMEO`/`SO_SNDTIMEO`) e di 10 s per l'esecuzione del comando (`timeout`), cosi' un client lento non blocca il thread all'infinito.
- SIGINT/SIGTERM sono gestiti solo dal thread principale: il server smette di accettare e attende i thread ancora attivi.
- L'output e' letto con `fread()` e inviato con `send_all()` (gestisce gli invii parziali ed e' sicuro anche con output binario; la traccia suggerisce `fgets()` + `send()`, equivalente per l'output testuale).

## Versione sicura e versione vulnerabile

`make` costruisce la versione **sicura**: rifiuta l'avvio come root, ascolta solo su 127.0.0.1 e ammette solo i comandi della whitelist
(`ls`, `pwd`, `whoami`, `date`, `uptime`, `hostname`, `uname`, `id`, `df`, `free`, `echo`, `ps`) con un insieme ristretto di opzioni brevi.
Sono rifiutati i metacaratteri `; | & $ \ < > ( ) ` ' " { }`, le opzioni lunghe (`--xxx`) e gli argomenti non previsti
(per esempio `date -f file`, che altrimenti permetterebbe di leggere file arbitrari).

`make vuln` costruisce `./server_vuln` (`-DVULNERABLE`): nessun filtro, funziona anche come root. **Usarlo solo in locale per le prove sperimentali della relazione**:

```
./server_vuln 8081
echo "ls; id"          | ./client 127.0.0.1 8081   # command injection
echo "cat /etc/passwd" | ./client 127.0.0.1 8081   # lettura di file arbitrari
echo "ls; id"          | ./client 127.0.0.1 8080   # stesso attacco sulla versione sicura: rifiutato
```

## Security Considerations

- **Command injection:** una stringa non filtrata passata a `popen()` viene interpretata da `/bin/sh` (`;`, `|`, `&&`). Mitigazione: whitelist di comandi e opzioni, oppure `fork`/`exec` con argomenti espliciti.
- **Nessuna autenticazione:** chiunque raggiunga la porta puo' inviare comandi.
- **Nessuna crittografia:** traffico in chiaro, intercettabile (es. Wireshark). Soluzione: TLS.
- **Privilegio minimo:** se il server gira come root, un comando iniettato controlla tutta la macchina.
