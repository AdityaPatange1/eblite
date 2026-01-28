# EBLite - Enhanced Database Lite

A fast, lightweight SQL database engine in C with modern features including ACID transactions, distributed consensus, and JSON support.

## Features

- **Hybrid Storage Engine**: B+Tree indexes + LSM-Tree data storage
- **ACID Transactions**: Two-Phase Locking (2PL) with deadlock detection
- **Write-Ahead Logging**: ARIES-style recovery with checkpointing
- **SQL Support**: Full SQL parser with JOINs, subqueries, aggregates
- **JSON Support**: Native JSON type with path queries
- **Distributed**: Raft consensus, sharding, replication
- **BLOB Storage**: External storage for large objects

## Quick Start

### Building

```bash
# Build library and CLI
make

# Debug build with sanitizers
make debug

# Release build (optimized)
make release

# Run tests
make test

# Install to system
make install
```

### Using the CLI

```bash
# Start interactive shell
./eblite-cli mydb.db

# Execute SQL file
./eblite-cli mydb.db < script.sql

# One-liner
./eblite-cli mydb.db "SELECT * FROM users"
```

### C API Example

```c
#include <eblite.h>

int main() {
    // Open database
    eblite *db;
    int rc = eblite_open("mydb.db", &db);
    if (rc != EBLITE_OK) {
        fprintf(stderr, "Error: %s\n", eblite_errmsg(db));
        return 1;
    }

    // Execute SQL
    eblite_stmt *stmt;
    rc = eblite_prepare(db, "SELECT id, name FROM users WHERE active = 1", &stmt);
    if (rc == EBLITE_OK) {
        while (eblite_step(stmt) == EBLITE_ROW) {
            int64_t id = eblite_column_int64(stmt, 0);
            const char *name = eblite_column_text(stmt, 1);
            printf("User %lld: %s\n", id, name);
        }
        eblite_finalize(stmt);
    }

    // Close database
    eblite_close(db);
    return 0;
}
```

## SQL Reference

### Data Types

| Type | Description |
|------|-------------|
| INTEGER | 64-bit signed integer |
| REAL | 64-bit floating point |
| TEXT | UTF-8 string |
| BLOB | Binary data |
| JSON | JSON document |
| DATETIME | Date and time with microseconds |

### DDL Statements

```sql
-- Create table
CREATE TABLE users (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL,
    email TEXT UNIQUE,
    data JSON,
    created_at DATETIME DEFAULT CURRENT_TIMESTAMP
);

-- Create index
CREATE INDEX idx_users_email ON users(email);

-- Drop table/index
DROP TABLE users;
DROP INDEX idx_users_email;
```

### DML Statements

```sql
-- Insert
INSERT INTO users (name, email) VALUES ('Alice', 'alice@example.com');

-- Select
SELECT * FROM users WHERE id = 1;
SELECT name, email FROM users ORDER BY name LIMIT 10;

-- Update
UPDATE users SET name = 'Bob' WHERE id = 1;

-- Delete
DELETE FROM users WHERE id = 1;
```

### Joins

```sql
SELECT u.name, o.total
FROM users u
INNER JOIN orders o ON u.id = o.user_id
WHERE o.status = 'completed';

SELECT u.name, COALESCE(o.total, 0) as total
FROM users u
LEFT JOIN orders o ON u.id = o.user_id;
```

### Aggregates

```sql
SELECT
    category,
    COUNT(*) as count,
    SUM(price) as total,
    AVG(price) as average
FROM products
GROUP BY category
HAVING COUNT(*) > 5
ORDER BY total DESC;
```

### JSON Operations

```sql
-- JSON path access
SELECT data->>'name' FROM users;
SELECT data->'address'->>'city' FROM users;

-- JSON containment
SELECT * FROM users WHERE data @> '{"role": "admin"}';

-- JSON array access
SELECT data->'tags'->>0 FROM users;
```

### Subqueries

```sql
SELECT * FROM users
WHERE id IN (SELECT user_id FROM orders WHERE total > 100);

SELECT name, (SELECT COUNT(*) FROM orders WHERE user_id = users.id) as order_count
FROM users;
```

## Architecture

### Storage Layer

```
+---------------------------------------------+
|              Buffer Pool (LRU-K)             |
+---------------------------------------------+
|  B+Tree Indexes  |   LSM-Tree Data Store    |
|  (16KB pages)    |   (MemTable + SSTables)  |
+---------------------------------------------+
|           Write-Ahead Log (ARIES)            |
+---------------------------------------------+
```

### Query Processing

```
SQL Text -> Lexer -> Parser -> AST -> Planner -> Executor -> Results
                               |
                           Optimizer
                     (cost-based, join ordering)
```

### Distributed Architecture

```
+---------------------------------------------+
|              Client Requests                 |
+---------------------------------------------+
                    |
+---------------------------------------------+
|           Shard Router                       |
|     (consistent hashing / range-based)       |
+---------------------------------------------+
                    |
+---------------------------------------------+
|   Shard 1    |   Shard 2    |   Shard 3     |
|  (Node A)    |  (Node B)    |   (Node C)    |
|              |              |               |
|  Primary     |  Primary     |   Primary     |
|  + Replicas  |  + Replicas  |   + Replicas  |
+---------------------------------------------+
                    |
         +-----------------------+
         |   Raft Consensus      |
         |  (leader election,    |
         |   log replication)    |
         +-----------------------+
```

## Configuration

### Database Options

```c
eblite_config config = {
    .page_size = 16384,           // 16KB pages
    .cache_size = 1024,           // 1024 pages in buffer pool
    .wal_mode = EBLITE_WAL_FULL,  // Full WAL mode
    .sync_mode = EBLITE_SYNC_NORMAL,
    .journal_size_limit = 67108864, // 64MB journal
};
eblite_open_v2("mydb.db", &db, &config);
```

### Transaction Isolation

```c
// Set isolation level
eblite_exec(db, "SET TRANSACTION ISOLATION LEVEL SERIALIZABLE");

// Or per-transaction
eblite_begin_ex(db, EBLITE_TXN_SERIALIZABLE);
```

### Distributed Configuration

```c
eb_cluster_config cluster_config = {
    .node_id = 1,
    .node_addr = "192.168.1.10",
    .rpc_port = 5432,
    .raft_port = 5433,
    .seed_addrs = (char*[]){"192.168.1.11:5432", "192.168.1.12:5432"},
    .seed_count = 2,
};
```

## Performance

### Benchmarks (Single Node)

| Operation | Throughput |
|-----------|------------|
| Point reads | ~100K ops/sec |
| Range scans | ~50K rows/sec |
| Inserts | ~50K ops/sec |
| Updates | ~30K ops/sec |

### Tuning Tips

1. **Buffer Pool Size**: Set cache_size to ~25% of available RAM
2. **WAL Mode**: Use WAL_FULL for durability, WAL_MEMORY for speed
3. **Indexes**: Create indexes on frequently queried columns
4. **Batch Operations**: Use transactions for bulk inserts/updates

## Project Structure

```
eblite/
├── include/
│   └── eblite.h           # Public API header
├── src/
│   ├── core/              # Core utilities
│   │   ├── memory.c/h     # Arena + pool allocators
│   │   ├── error.c/h      # Error handling
│   │   └── hash.c/h       # Hash functions
│   ├── parser/            # SQL Parser
│   │   ├── lexer.c/h      # SQL tokenizer
│   │   ├── parser.c/h     # Recursive descent parser
│   │   └── ast.c/h        # AST nodes
│   ├── storage/           # Storage Engine
│   │   ├── page.c/h       # 16KB page structures
│   │   ├── buffer.c/h     # Buffer pool (LRU-K)
│   │   ├── btree.c/h      # B+Tree indexes
│   │   ├── lsm.c/h        # LSM-Tree storage
│   │   └── wal.c/h        # Write-ahead log
│   ├── txn/               # Transaction Management
│   │   ├── txn.c/h        # Transaction manager
│   │   └── lock.c/h       # 2PL lock manager
│   ├── catalog/           # System Catalog
│   │   └── catalog.c/h    # Schema management
│   ├── planner/           # Query Planning
│   │   └── planner.c/h    # Cost-based optimizer
│   ├── executor/          # Query Execution
│   │   └── executor.c/h   # Volcano-style executor
│   ├── types/             # Data Types
│   │   ├── json.c/h       # JSON support
│   │   ├── blob.c/h       # BLOB storage
│   │   └── datetime.c/h   # Date/time types
│   ├── distributed/       # Distributed Features
│   │   ├── raft.c/h       # Raft consensus
│   │   ├── rpc.c/h        # Binary RPC layer
│   │   ├── cluster.c/h    # Cluster management
│   │   ├── shard.c/h      # Sharding
│   │   ├── replica.c/h    # Replication
│   │   └── dtxn.c/h       # Distributed transactions
│   └── api/               # API Layer
│       └── api.c          # C API implementation
├── tools/
│   └── eblite-cli.c       # CLI tool
├── tests/                 # Test suite
├── docs/                  # Documentation
├── Makefile               # Build system
└── README.md              # This file
```

## Building from Source

### Requirements

- GCC or Clang
- GNU Make
- POSIX-compliant system (Linux, macOS, BSD)

### Build Options

```bash
# Standard build
make

# With debug symbols and sanitizers
make debug

# Optimized release build
make release

# Build static library only
make static

# Build shared library
make shared

# Clean build artifacts
make clean
```

## License

MIT License - see LICENSE file for details.

## Contributing

1. Fork the repository
2. Create a feature branch
3. Make your changes
4. Run tests: `make test`
5. Submit a pull request
