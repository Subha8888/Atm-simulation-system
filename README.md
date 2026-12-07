# ATM Simulation System

A college project demonstrating an ATM-style web interface with an HTTP server written in C and persistent SQLite storage.

## Project structure

```text
ATM-Simulation-System/
├── frontend/
│   ├── index.html
│   ├── style.css
│   └── app.js
├── backend/
│   ├── include/atm.h
│   ├── src/
│   │   ├── main.c
│   │   ├── atm_core.c
│   │   ├── http_server.c
│   │   └── storage_sqlite.c
│   └── tests/test_atm.c
├── .gitignore
└── README.md
```

## Requirements

- A C compiler (GCC or Clang)
- SQLite development library (`sqlite3`)
- Git (for publishing)

## Build and run (Linux / Ubuntu / WSL)

Install dependencies:

```bash
sudo apt update
sudo apt install build-essential libsqlite3-dev git
```

From the project root, compile:

```bash
gcc -std=c11 -Wall -Wextra -Ibackend/include \
  backend/src/main.c backend/src/atm_core.c \
  backend/src/http_server.c backend/src/storage_sqlite.c \
  -lsqlite3 -o atm_server
```

Start the server from the project root:

```bash
./atm_server --port 8090 --db atm.db --frontend frontend
```

Open **http://localhost:8090** in your browser. The SQLite database file (`atm.db`) is created when the application initializes storage.

## Build and run (Windows)

Use MSYS2/MinGW-w64 with GCC and the SQLite development package installed. From the project root, compile with the SQLite include and library paths configured for your installation. A typical command is:

```bash
gcc -std=c11 -Wall -Wextra -Ibackend/include \
  backend/src/main.c backend/src/atm_core.c \
  backend/src/http_server.c backend/src/storage_sqlite.c \
  -lsqlite3 -lws2_32 -o atm_server.exe
```

Then run:

```powershell
.\atm_server.exe --port 8090 --db atm.db --frontend frontend
```

If GCC cannot find `sqlite3.h` or `-lsqlite3`, install/configure the SQLite development files for your compiler. Keep the `frontend` folder beside the executable and run the command from the repository root.

## Important notes

- GitHub stores and displays the source code; GitHub Pages only serves static files. It cannot run this C server or host its live SQLite database. To use the complete application online, deploy the C backend and persistent database on a server that supports them.
- Do not publish real customer information, real card numbers, PINs, passwords, or a live database file.
- This is an educational simulation, not production banking software. Review and harden authentication, secrets, transport security, input validation, and deployment configuration before exposing it to the internet.
- The source currently defines a default technician/admin PIN in `backend/include/atm.h`. Change it before sharing a public deployment; do not use the sample value for a real system.

## Publish on GitHub

1. Sign in at https://github.com/ and create a new repository named `ATM-Simulation-System`.
2. Choose **Public** or **Private** as appropriate for your college submission.
3. Extract this ZIP file on your computer.
4. Open the extracted project folder. It should contain `README.md`, `.gitignore`, `frontend/`, and `backend/`.
5. On the new GitHub repository page, choose **Add file → Upload files**.
6. Drag the contents of this project folder into the upload area (upload the folders and files, not the ZIP file itself).
7. Enter a commit message such as `Add ATM Simulation System` and click **Commit changes**.

After committing, refresh the repository page. If the files and folders are visible, the source code has been published to GitHub.
