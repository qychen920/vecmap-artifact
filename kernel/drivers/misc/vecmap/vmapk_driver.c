// SPDX-License-Identifier: GPL-2.0
/*
 * vmapk_driver: the kernel entry point of the VecMap user-space runtime.
 *
 * Registers /dev/mybdev. The request layouts and ioctl numbers are shared with
 * vmap.hpp; keep both files in step.
 *
 *   LOOKUP / VECTOR_LOOKUP  is a page mapped already? Never faults a page in.
 *   BATCHPF                 vector page fault (VPF) on up to 256 addresses.
 *   INIT                    allocate the calling thread's batch controller.
 *   PRINT_PROFILER          dump the controller's timers to the kernel log.
 *
 * Every request is checked before it reaches the batch-fault path in mm/,
 * because that path trusts its caller: it does not bound the address count,
 * it applies the VMA of the first address to the whole batch, and it leaves
 * folios locked when one address lies beyond the end of the file.
 *
 * These checks make the device usable by a trusted, unprivileged account on a
 * dedicated machine. They are not a security boundary against a hostile user;
 * see README.md for what remains open.
 */
#include <linux/capability.h>
#include <linux/fs.h>
#include <linux/hugetlb.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/pagemap.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/userfaultfd_k.h>

#define DEVICE_NAME "mybdev"
#define TAG_IOCTL_MAGIC 'T'

/* ABI constant: must equal MAX_PFPA_ADDR_NUM in vmap.hpp. */
#define MAX_PFPA_ADDR_NUM 256
static_assert(MAX_PFPA_ADDR_NUM == MAX_USER_ADDR_NUM);

#define IOCTL_BMAPK_LOOKUP _IOWR(TAG_IOCTL_MAGIC, 1, unsigned long)
#define IOCTL_BMAPK_BATCHPF _IOW(TAG_IOCTL_MAGIC, 2, unsigned long)
#define IOCTL_BMAPK_INIT _IO(TAG_IOCTL_MAGIC, 3)
#define IOCTL_BMAPK_PRINT_PROFILER _IO(TAG_IOCTL_MAGIC, 4)
#define IOCTL_BMAPK_VECTOR_LOOKUP _IOWR(TAG_IOCTL_MAGIC, 5, unsigned long)

static bool pf_probe_no_mark_accessed;
module_param(pf_probe_no_mark_accessed, bool, 0644);
MODULE_PARM_DESC(pf_probe_no_mark_accessed,
		 "Use the same remote GUP probe and locks, without FOLL_TOUCH");

/* Also exposed by /sys/module/vmapk_driver/version for run provenance. */
MODULE_VERSION("remote-gup-no-touch-v2-checked");
MODULE_INFO(pf_probe_no_mark_backend, "remote-gup-no-touch-v1");

struct vmapk_lookup_req {
	unsigned long addr;	/* user virtual address */
	uint32_t flag;		/* out: 0 = mapped, 1 = access would fault */
};

struct vmapk_vector_lookup_req {
	uint64_t addr[MAX_PFPA_ADDR_NUM];
	uint64_t flag[MAX_PFPA_ADDR_NUM];	/* out, as above */
	uint64_t addr_cnt;
};

/* ---- per-thread batch controller ------------------------------------- */

/*
 * The kernel keeps the controller in task_struct and copies the pointer to
 * every child on clone(). A child must not use its parent's controller: the
 * two would fill the same arrays without a lock. Record the owner in
 * page_fault_user_addrs[], which nothing else in the kernel uses.
 */
static void controller_set_owner(struct batch_page_fault_controller *ctrl)
{
	ctrl->page_fault_user_addrs[0] = (uint64_t)(uintptr_t)current;
	ctrl->page_fault_user_addrs[1] = current->start_boottime;
}

static bool controller_is_own(const struct batch_page_fault_controller *ctrl)
{
	return ctrl->page_fault_user_addrs[0] == (uint64_t)(uintptr_t)current &&
	       ctrl->page_fault_user_addrs[1] == current->start_boottime;
}

static int ensure_controller(void)
{
	struct batch_page_fault_controller *ctrl = current->bpf_ctrl;
	int i;

	if (likely(ctrl && controller_is_own(ctrl)))
		return 0;

	/* Drop an inherited pointer only; the controller is its owner's. */
	current->bpf_ctrl = NULL;
	init_batch_page_fault_controller();
	ctrl = current->bpf_ctrl;
	if (!ctrl)
		return -ENOMEM;

	for (i = 0; i < MAX_USER_ADDR_NUM; i++) {
		if (!ctrl->pf_infos[i].sractl)
			goto free_controller;
	}
	controller_set_owner(ctrl);
	return 0;

free_controller:
	current->bpf_ctrl = NULL;
	for (i = 0; i < MAX_USER_ADDR_NUM; i++)
		kfree(ctrl->pf_infos[i].sractl);
	kfree(ctrl);
	return -ENOMEM;
}

/* ---- presence probe --------------------------------------------------- */

static long probe_remote_nofault(struct mm_struct *mm, unsigned long uaddr,
				 struct page **page, int *locked, bool no_mark)
{
	if (no_mark)
		return get_user_pages_remote_nofault_no_mark(mm, uaddr, 1,
							     page, locked);
	return get_user_pages_remote(mm, uaddr, 1, FOLL_NOFAULT | FOLL_GET,
				     page, locked);
}

/*
 * Probe one address. Called and returns with mmap_lock held for reading, but
 * may drop and retake it. Returns true if the page is mapped.
 */
static bool probe_locked(struct mm_struct *mm, unsigned long uaddr,
			 bool no_mark)
{
	for (;;) {
		struct page *page = NULL;
		int locked = 1;
		long ret = probe_remote_nofault(mm, uaddr, &page, &locked,
						no_mark);

		if (ret == 1)
			put_page(page);

		if (ret != -EAGAIN && ret != -EBUSY) {
			if (!locked)
				mmap_read_lock(mm);
			return ret == 1;
		}

		if (locked)
			mmap_read_unlock(mm);
		cond_resched();
		mmap_read_lock(mm);
		if (fatal_signal_pending(current))
			return false;
	}
}

static long ioctl_lookup(void __user *arg)
{
	bool no_mark = READ_ONCE(pf_probe_no_mark_accessed);
	struct mm_struct *mm = current->mm;
	struct vmapk_lookup_req req;

	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;

	if (!access_ok((void __user *)req.addr, 1)) {
		/* Existing ABI: an address outside user space reports 0. */
		req.flag = 0;
	} else {
		mmap_read_lock(mm);
		req.flag = probe_locked(mm, req.addr, no_mark) ? 0 : 1;
		mmap_read_unlock(mm);
	}

	return copy_to_user(arg, &req, sizeof(req)) ? -EFAULT : 0;
}

/* noinline: keeps the 4 KiB request out of the other ioctls' stack frames. */
static noinline long ioctl_vector_lookup(void __user *arg)
{
	bool no_mark = READ_ONCE(pf_probe_no_mark_accessed);
	struct mm_struct *mm = current->mm;
	struct vmapk_vector_lookup_req vreq;
	uint64_t i;

	if (copy_from_user(&vreq, arg, sizeof(vreq)))
		return -EFAULT;
	if (vreq.addr_cnt > MAX_PFPA_ADDR_NUM)
		return -EINVAL;

	mmap_read_lock(mm);
	for (i = 0; i < vreq.addr_cnt; i++) {
		unsigned long uaddr = (unsigned long)vreq.addr[i];

		vreq.flag[i] = !access_ok((void __user *)uaddr, 1) ||
			       !probe_locked(mm, uaddr, no_mark);
	}
	mmap_read_unlock(mm);

	return copy_to_user(arg, &vreq, sizeof(vreq)) ? -EFAULT : 0;
}

/* ---- vector page fault ------------------------------------------------ */

/* Can the batch-fault path in mm/ handle a read fault in this VMA? */
static bool vma_supports_vpf(struct vm_area_struct *vma)
{
	return (vma->vm_flags & VM_READ) && vma->vm_file && vma->vm_ops &&
	       vma->vm_ops->bmap_fault && vma->vm_ops->wait_other_thread &&
	       !is_vm_hugetlb_page(vma) && !userfaultfd_armed(vma);
}

/*
 * Fault in addrs[0..cnt) with mmap_lock held for reading. A VPF is a prefetch:
 * an address it cannot serve is skipped, and the program's own access then
 * takes the normal page-fault path, including any signal.
 */
static void vpf_locked(uint64_t *addrs, size_t cnt)
{
	struct mm_struct *mm = current->mm;
	size_t done = 0;

	while (done < cnt && !fatal_signal_pending(current)) {
		struct vm_area_struct *vma = vma_lookup(mm, addrs[done]);
		size_t end = done, usable = done, i;
		pgoff_t file_pages;

		if (!vma) {
			done++;
			continue;
		}

		/*
		 * Move the addresses of this VMA to the front. With one VMA,
		 * the common case, no element moves and the order is kept.
		 */
		for (i = done; i < cnt; i++) {
			if (addrs[i] >= vma->vm_start && addrs[i] < vma->vm_end) {
				swap(addrs[end], addrs[i]);
				end++;
			}
		}

		if (vma_supports_vpf(vma)) {
			file_pages = DIV_ROUND_UP(
				i_size_read(file_inode(vma->vm_file)),
				PAGE_SIZE);
			for (i = done; i < end; i++) {
				if (linear_page_index(vma, addrs[i]) <
				    file_pages) {
					swap(addrs[usable], addrs[i]);
					usable++;
				}
			}
			if (usable > done)
				bmap_handle_mm_fault(vma, addrs + done,
						     usable - done,
						     FAULT_FLAG_DEFAULT,
						     (vm_fault_t *)current->bpf_ctrl->rets);
		}
		done = end;
	}
}

static noinline long ioctl_batch_page_fault(void __user *arg)
{
	struct batch_user_addrs u_addrs;
	int ret;

	if (copy_from_user(&u_addrs, arg, sizeof(u_addrs)))
		return -EFAULT;
	if (u_addrs.cnt > MAX_PFPA_ADDR_NUM)
		return -EINVAL;
	if (!u_addrs.cnt)
		return 0;

	ret = ensure_controller();
	if (ret)
		return ret;

	/* Same timer names as filemap_batch_page_fault(). */
	profiler_begin("mmap lock");
	mmap_read_lock(current->mm);
	profiler_begin("bmap_handle_mm_fault");
	vpf_locked(u_addrs.user_addrs, u_addrs.cnt);
	profiler_end("bmap_handle_mm_fault");
	mmap_read_unlock(current->mm);
	profiler_end("mmap lock");
	return 0;
}

static long ioctl_print_profiler(void)
{
	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!current->bpf_ctrl || !controller_is_own(current->bpf_ctrl))
		return -ENODATA;
	profiler_print(&current->bpf_ctrl->timer);
	return 0;
}

static long tag_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	void __user *uarg = (void __user *)arg;

	if (!current->mm)
		return -EINVAL;

	switch (cmd) {
	case IOCTL_BMAPK_INIT:
		return ensure_controller();
	case IOCTL_BMAPK_PRINT_PROFILER:
		return ioctl_print_profiler();
	case IOCTL_BMAPK_BATCHPF:
		return ioctl_batch_page_fault(uarg);
	case IOCTL_BMAPK_LOOKUP:
		return ioctl_lookup(uarg);
	case IOCTL_BMAPK_VECTOR_LOOKUP:
		return ioctl_vector_lookup(uarg);
	default:
		return -ENOTTY;
	}
}

static const struct file_operations tag_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = tag_ioctl,
};

/*
 * No .mode: the node is created 0600 root. ae/admin/ installs a udev rule that
 * opens it to one group.
 */
static struct miscdevice tag_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = DEVICE_NAME,
	.fops = &tag_fops,
};

module_misc_device(tag_dev);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("VecMap vector page fault device");
