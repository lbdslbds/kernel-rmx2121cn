#!/usr/bin/env python3
"""Add bounded policy checks to the pinned ACK only in the QEMU UFS build."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess

HERE = Path(__file__).resolve().parent
FILE = "drivers/ufs/core/ufshcd.c"
BASE = "adbd577432025aa732ba57759d87e3f19041fc945fab73c85e5b95edf77c5898"
SCSI = r"""
	if (!rmx_ufs_scsi_allowed(cmd->cmnd[0], cmd->cmnd[1],
				  cmd->sc_data_direction != DMA_NONE &&
				  cmd->sc_data_direction != DMA_FROM_DEVICE)) {
		pr_notice("RMX_UFS_GUARD scsi-denied op=%02x\n", cmd->cmnd[0]);
		set_host_byte(cmd, DID_BAD_TARGET);
		scsi_done(cmd);
		return 0;
	}
"""
QUERY = r"""
	const struct utp_upiu_req *req = lrbp->ucd_req_ptr;

	if (req->header.transaction_code == UPIU_TRANSACTION_QUERY_REQ) {
		if (!rmx_ufs_query_allowed(req->header.query_function, req->qr.opcode,
					   req->qr.idn, req->qr.index, req->qr.selector,
					   req->header.data_segment_length != 0)) {
			pr_notice("RMX_UFS_GUARD query-denied op=%02x idn=%02x\n",
				  req->qr.opcode, req->qr.idn);
			return -EROFS;
		}
		if (req->qr.opcode == UPIU_QUERY_OPCODE_SET_FLAG)
			pr_notice("RMX_UFS_GUARD init-flag idn=%02x\n", req->qr.idn);
	} else if (req->header.transaction_code != UPIU_TRANSACTION_NOP_OUT ||
		   req->header.data_segment_length) {
		pr_notice("RMX_UFS_GUARD transaction-denied\n");
		return -EROFS;
	}
"""


def sha(blob):
    return hashlib.sha256(blob).hexdigest()


def edit(base):
    if sha(base) != BASE:
        raise ValueError("unexpected UFS core revision")
    policy = (HERE / "media-policy.h").read_text(encoding="utf-8")
    original = base.decode()
    if original.count("ufshcd_send_command(hba,") != 2:
        raise ValueError("unexpected command submission paths")
    anchors = [
        ("/**\n * ufshcd_queuecommand - main entry point for SCSI requests", policy + "\n", True),
        ("\tstruct ufs_hw_queue *hwq = NULL;\n\n\tswitch (hba->ufshcd_state) {",
         "\tstruct ufs_hw_queue *hwq = NULL;\n" + SCSI + "\n\tswitch (hba->ufshcd_state) {", False),
        ("\tufshcd_add_query_upiu_trace(hba, UFS_QUERY_SEND, lrbp->ucd_req_ptr);", QUERY + "\n", True)]
    for anchor, insertion, retain in anchors:
        if original.count(anchor) != 1:
            raise ValueError("ambiguous UFS integration anchor")
        original = original.replace(anchor, insertion + (anchor if retain else ""))
    return original.encode(), sha(policy.encode())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("report", type=Path)
    parser.add_argument("--verify-and-restore", action="store_true")
    args = parser.parse_args()
    path = args.source / FILE
    base = subprocess.check_output(["git", "-C", args.source, "show", "HEAD:" + FILE])
    modified, policy = edit(base)
    record = dict(path=FILE, before=BASE, after=sha(modified), policy_sha256=policy, qemu_only=True)
    if args.verify_and_restore:
        if path.read_bytes() != modified or json.loads(args.report.read_bytes()) != record:
            raise ValueError("UFS source changed during Kbuild")
        path.write_bytes(base)
    else:
        if path.read_bytes() != base or args.report.exists():
            raise ValueError("unexpected pre-existing UFS changes")
        path.write_bytes(modified)
        args.report.write_text(json.dumps(record, indent=2) + "\n")


if __name__ == "__main__":
    main()
