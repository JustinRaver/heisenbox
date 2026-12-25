// Safe Rust without a data race. The lock is given back between the look at the balance and
// the withdrawal, so two customers can take the same money.
//
//   rustup target add riscv64gc-unknown-linux-musl
//   rustc -g -O --target riscv64gc-unknown-linux-musl -C target-feature=+crt-static \
//     -C linker=rust-lld examples/withdraw.rs
//   heisenbox test ./withdraw
use std::sync::{Arc, Mutex};
use std::thread;

fn withdraw(balance: &Mutex<i32>, amount: i32) -> i32 {
    if *balance.lock().unwrap() < amount {
        return 0;
    }
    *balance.lock().unwrap() -= amount;
    amount
}

fn main() {
    let balance = Arc::new(Mutex::new(100));
    let customers: Vec<_> = (0..2)
        .map(|_| {
            let balance = Arc::clone(&balance);
            thread::spawn(move || withdraw(&balance, 80))
        })
        .collect();
    let paid: i32 = customers.into_iter().map(|c| c.join().unwrap()).sum();
    assert!(paid <= 100, "paid {} out of 100", paid);
}
